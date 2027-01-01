# Sm8750UsbHost

USB host mode and the Type-C port of piano for native macOS 27: the DWC3 at `usb@a600000` as an xHCI (its first 32 KiB), the
QMP USB3/DP combo PHY's Type-C mux, the DIO4485 SBU switch, the PMIH010x Type-C block, and the DSP's port notifications and UCSI
connector status (levels 3 and 4, from PianoPower). Separate from Sm8750Dwc3 (the device-mode debug console keeps the
controller unless a host level is asked for, or both sides' hand-off switches are on).

- `sm8750-usbhost=1` surveys the controller, PHY and Type-C state.
  PMIC observation requires `sm8750-usbhost-spmi=1` (default 0).
  Level 2 additionally watches port changes.
- Levels 3 and 4 consume port events and UCSI status respectively.
  PianoAdsp starts the DSP unconditionally. PianoPower owns UCSI.
  Managed switching to target 5 or 6 requires `sm8750-usb-handoff=1`
  when the gadget owns the port.
- Standalone 5 runs a minimal xHCI probe and 6 uses the Apple stack.
  Both fall back to level 1 with `sm8750-usb>=2`. The standalone
  `sm8750-usbhost-back` option does not time managed sessions.
  Select A2 explicitly with `sm8750-usbhost-a2=1`, even at level 6.

Architecture and integration details: [docs/ARCHITECTURE.en.md](../../../../../docs/ARCHITECTURE.en.md).

| File | What |
|---|---|
| `Sm8750UsbHost.cpp` | the IOService on IOPlatformExpertDevice; the survey thread, its log lines, the watch, the `sm8750-usbhost-survey` property; levels 3 and 4 (the port events' and snapshot's client, the port manager's loop, the properties, the live host session and Sm8750Dwc3's hand-off); levels 5 and 6 (KernelHal, DMA region, SMMU route, `Sm8750UsbHostNub` and its interrupt, the Apple-stack watch, `sm8750-usbhost-host`) |
| `Ucsi.h` | portable: UCSI's framing on GLINK, the mailbox, CCI, the commands, GET_CAPABILITY / CONNECTOR_CAPABILITY / CONNECTOR_STATUS / ERROR_STATUS, the supported-notifications rule, the port notification |
| `UcsiClient.h` | portable: the UCSI client (init, commands with their acknowledgements, connector changes, the poll fallback, failures and retries, SET_UOR as a test switch) |
| `PortRole.h` | portable: the port's witnesses together (role, power direction, orientation), the session's view of the port (the committed status, PianoPower's detach count) and the role switch (debounce, device at once, no retry after a failure) |
| `UsbHostSurvey.h` | portable: what level 1 loads and under which gate (no store in the file), the decoders (DWC3, xHCI, QMP, PMIC Type-C), the orientation witnesses, the role policy |
| `XhciHost.h` | portable: the host switch and back, the xHCI probe (reset, rings, run, No-Op, ports, stop), every store through a Hal |
| `drivers/common/smmu/SmmuIdentity.h` | Shared SID 0x40 identity mapping |
| `UsbHostHw.h` | the facts, each block with its source |
| `tests/usbhost_host.cpp` | host tests of the survey against register models (what is and is never loaded, the gates, the decoders, the walk's bounds, the policy) |
| `tests/xhcihost_host.cpp` | host tests of level 5 against a model of the core, the glue, the GCC gates and an xHCI executing its rings (gates, order, hi-lo, No-Op, wraps, ports) |
| `tests/smmu_identity_host.cpp` | host tests of the identity map against a model of piano's apps SMMU |
| `tests/ucsi_host.cpp` | host tests of the UCSI client, the witnesses and the switch against a simulated PPM (1.10 and 2.0; plugs, the Mac, a dock's swap, unplugs, no notifications, BUSY, stuck and refused writes, a generation's end, SET_UOR accepted/unsupported/rejected, a change storm, a bogus connector) |

## Managed sessions

The seeded desktop uses `sm8750-usb-handoff=1 sm8750-usb-smmu=2 sm8750-usbhost=4 sm8750-usbhost-handoff=6 sm8750-usbhost-a2=1`.
Both roles share the identity domain. Normal sessions have no timeout.
Confirmed detach or committed role loss returns ownership. A successful
role-loss return permits re-entry on a fresh eligible observation.
Confirm device halt, Apple stop, xHCI reset, device role and gadget reclaim.
An unconfirmed stop pins DMA/controller ownership for the image's boot guard.
The gadget then enumerates CDC and its network function afresh and replays its
console. Their recovery is a tablet acceptance condition, not implied by host
model tests.
Only the diagnostic loan uses `sm8750-usbhost-diagnostic-seconds=60`
(1–3600 seconds). Timing starts before switching. Removal after a device
was observed can end it earlier.

With the additional diagnostic-only `sm8750-usbhost-test-loan=1`, root writes
`kern.sm8750_usbhost_loan=1` once after confirming console and ssh. This bypasses
the partner/VBUS entry policy to test an empty root port; it does not assert VBUS
negotiation or source power. The deadline still applies even with no partner,
no port event, or no further control-channel traffic. Normal role entry is
suppressed in this diagnostic mode. Apple's driver sets USBCMD.EWE, so even an
empty port gives an MFINDEX Wrap Event every 2.048 s: the watch's interrupt
counts and ERDP show whether events reach Apple's handler.

The nub's interrupt source follows IOService's contract (`NubInterrupt.h`):
Apple's driver registers it, unregisters it when its event source leaves the
work loop and registers it again within one session, and every registration
can be enabled. Only the end of the session refuses enables. The source is
SPI 133. The gadget releases the mux on handoff. Only disabled host
interrupts (`sm8750-usbhost-irq=0`), unavailable IRQ or a tripped source
require 1 ms polling. `tests/smmu_identity_host.cpp` exercises identity
readback, ownership, rollback and bounded diagnostic decisions.

PianoPower alone drives the UCSI mailbox. Sm8750UsbHost reads its locked
connector snapshot (`sm8750_usbc_observation`); it never sends
reset/ACK/SET_UOR.
The snapshot preserves the accepted status layout (including UCSI 2.x
orientation) and expires independently of publisher progress. Host mode is
entered on a fresh snapshot only. The session then follows the last committed
status: a pending notification, link loss or an expired snapshot leaves it
standing, as Linux keeps the USB role until the next connector status
(`ucsi.c`), and the detach count PianoPower publishes on IOResources
(`PianoUsbcPresence`) ends the connection at each detach UCSI confirmed.
`PortSession` retains committed orientation and VBUS while UCSI refreshes.
`pendingPanOrientation` triggers another GPIO61 sample when a live PAN
awaits agreement. For `kMuxUsb3Dp`, `liveOrientation` takes the PHY hint
from the resolved SuperSpeed lane even if GPIO61 lags.

The diagnostic loan waits for a fresh snapshot, but does not claim a VBUS
source or request a role swap. The A2 class is checked before releasing CDC.

The Apple DMA readback gate checks DCBAAP, ERSTBA and ERDP against the identity
window. CRCR is status evidence only: xHCI 5.4.5, Table 5-24 specifies that its
command-ring pointer always reads zero. Checking that value as a DMA address
rejected usb-a2c after the DWC3 host switch and H5 No-Op had already succeeded.
`AppleDmaReadback.h` keeps the readable-pointer checks and reports which one
failed; loan-start failures log their step before cleanup. This gate does not
prove command DMA or peripheral enumeration. Verify Apple stop, callback drain and gadget reclaim separately.
