# Sm8750Dwc3

A USB device-mode debug channel for native macOS 27 on piano: the DWC3 controller behind the USB-C port, taken over from
the UEFI in device mode, enumerates on the Mac as CDC-ACM serial ports.

- port 0, the kernel console: the console log streamed live (replayed from boot when the Mac opens the port) and a kernel
  monitor (`help`, `usb`, `ioreg`, `peek`, `args`, `reset`, `panic`, ...);
- port 1, the user pipe `/dev/sm8750usb` (`sm8750-usb-shell=1`), for `userland/usb-shell/` (`sm8750-usb-shell`, `--development` only) or `log stream`;
- port 2, only with `sm8750-usb-hid=1` (`--development` only): input from the Mac into a keyboard and a pointer HID
  device (`Sm8750UsbHID`, PianoKeyboard's report descriptors);
- only with `sm8750-usb-net=1`: a CDC-NCM network function after the ports, an Ethernet link to the Mac (the Mac's own NCM
  driver; on the tablet `Sm8750UsbNet`, an IOEthernetController, not built-in: en0 is the built-in Wi-Fi's).

Architecture and current behavior: [docs/ARCHITECTURE.en.md](../../../../docs/ARCHITECTURE.en.md) and [SECURITY.en.md](../../../../SECURITY.en.md).

| File | What |
|---|---|
| `Sm8750Dwc3.cpp` | the IOService on IOPlatformExpertDevice; read-only probe, takeover, log tail, monitor, `/dev/sm8750usb`, the HID devices and their command thread |
| `Sm8750UsbNet.cpp`, `UsbNet.h` | the network function's macOS side: the IOEthernetController, its frame queues and receive thread (`sm8750-usb-net=1`) |
| `Dwc3Gadget.h` | portable DWC3 gadget core: event buffer, EP0 (chapter 9, CDC-ACM and CDC-NCM requests), bulk transfers, NTBs, EP0 trace and watchdog |
| `UsbDescriptors.h` | composite device, two or three ACM functions (IAD) and optionally the NCM function, USB 2.0 high/full speed |
| `Ncm.h` | NTB16 writer and parser, NTB parameters, NCM request codes, the frame queue, portable |
| `TxFifoPlan.h` | the TX FIFO layout of the IN endpoints in use (with the network function), portable |
| `HidInput.h` | the input port's line protocol (K/C/P/R/?) and line framing, portable |
| `SmmuStream.h` | SID 0x40. `sm8750-usb-smmu` 0 leaves routing intact, 1 bypasses and 2 uses the shared identity domain (desktop and managed handoff 6 default). Reclaim verifies the route. Bypass fallback is conditional. |
| `UsbIdle.h` | the USB thread's wait tiers (busy / open / configured / no host), `console_pstore_follow` wakeup, and the core interrupt handler's decision, portable |
| `UsbHandoff.h` | the controller hand-off to `Sm8750UsbHost`'s host mode (`sm8750-usb-handoff=1`): the platform function's asks and states, the USB thread's decision, portable |
| `UsbCold.h` | the cold start (`sm8750-usb-cold`, default auto): the inherited state read and judged, then GDSC/clocks, stop, the rails (RPMh under Sm8750Gpu's DRV-2 lock), the eUSB2 repeater and the M31 PHY from this driver's own tables; the test hook (`sm8750-usb-cold-sim`) and the link watch, portable |
| `Dwc3Regs.h`, `Sm8750UsbHw.h` | register facts, with their sources |
| `tests/` | host tests registered in `tests/host-tests.toml` (`usb-acm-rx`, `usb-ncm`, `usb-smmu-stream`, `usb-handoff`, `usb-log-cursor`, `usb-idle`, `usb-sleep`, `usb-hid-input`) |

Build: `tools/build` (`boards/piano/kc-modules.txt`). `Sm8750Dwc3` is inert without `sm8750-usb`. Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
## Charger changes and enumeration

PianoPower validates same-generation MCA type (`0x2000c`) and UCSI
presence before publishing the role. DWC3 feeds `UsbcRole` to `tick`.
With `sm8750-dwc3-wall-idle=1` the gadget can release `DCTL.RUN_STOP`
on chargers or empty ports. `UsbIdle.h` caps waits at 250 ms without
leeway when enabled and idle, unconfigured or link-asleep, or whenever
SPI 133 is unavailable. Earlier deadlines win. An active interrupt-driven
link has a 1 s backstop.

`Dwc3Gadget.h` debounces empty and eligible charger entry for 500 ms,
resetting on role change or detach. Unconfigured PD can enter directly.
A confirmed data host exits immediately. Non-PD exit requires 1000 ms.
Host evidence (none, seen, traffic, fresh) belongs to an attachment
generation. Fresh enumeration and resume override a conflicting snapshot.
Old traffic cannot protect a previous attachment indefinitely.
`sm8750-dwc3-wall-idle=0` disables this policy. `sm8750-usb-idle=0`
separately restores 1 ms polling.

Host mode: with `sm8750-usb-handoff=1` Sm8750UsbHost (levels 3/4 with `sm8750-usbhost-handoff=5|6`) may ask this driver to release
the controller (the device controller stopped, its event interrupt masked, the USB thread parked) and to reclaim it (the clocks
re-read, the whole takeover again); without it the controller is this driver's for the whole boot. The VBUS/session override store
re-reads the core's clocks right before it.
Normal boot path: the takeover no longer relies on what ABL fastboot leaves. `sm8750-usb-cold=auto` (default) reads the inherited state
and runs a cold start when it is not a running device controller, plus a link watch (no host within 15 s: a cold start; at most 3 a
boot). It takes Sm8750Gpu's GCC vote and DRV-2 lock words, so Sm8750Gpu is a library of `Sm8750Dwc3.json`. `sm8750-usb-cold=0` is the
takeover of before.
