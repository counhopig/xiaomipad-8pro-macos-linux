<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoPower (`drivers/soc/power`)

Battery, HyperOS 4 fast charging, hardware smart power-path bypass, UCSI Type-C coordinator, ADSP/GLINK transport, and AppleSMC `CHLS` charge-limit endpoint for Xiaomi Pad 8 Pro (`piano`).

## Role

- Brings up the ADSP subsystem, GLINK/QRTR router, dual BQ27Z561 gauges, and Xiaomi MCA charging interface (`Sm8750Power/Sm8750Adsp.cpp`, `PianoPower.cpp`).
- Runs the HyperOS 4 fast-charging engine (`McaPolicy.h`, `McaControl.h`, `McaPump.h`, `McaWorker.inc`), including OS4 `0x2003` smart power-path bypass and autonomous sleep 5 V Buck handover (IORegistry property `McaSleepHandover`, `serviceControl` in `McaWorker.inc`).
- Coordinates the opt-in SC8541 2:1 direct charge pump (`pump/`, `PumpSleep.h`).
- Serves the minimal `AppleSMC` / `AppleSMCClient` `CHLS` charge-limit endpoint (`AppleSMCBridge.cpp`, `SmcChargeLimit.h`) and publishes `NotChargingReason` bit 24 while holding at the limit.
- Owns the UCSI mailbox and publishes locked snapshots (`drivers/common/include/Sm8750UsbcContract.h`) consumed by `Sm8750UsbHost` and `Sm8750Dwc3`.
- `PowerHidService` in `PowerHidSensor.h` publishes pack temperature, net current (positive into the pack) and voltage in °C, A and V. Raw properties use centi-°C, µA and µV. Gauge failure or charger reset withdraws all three until valid. These are battery readings, independent of USB input.

## Boot Arguments & Defaults

`PianoAdsp` (`PianoAdsp::start` in `drivers/soc/adsp/PianoAdsp.cpp`) calls `sm8750_adsp_start()` unconditionally; there is no `sm8750-power` gate, and `sm8750-power-stop` / `sm8750-power-delay` are not parsed (`gKnobs` in `Sm8750Adsp.cpp` is fixed at `{0, 0, 1, 1, 0, 0, 0}`). `pump/PianoPump.cpp` parses no boot arguments directly (`piano-power-cp=1` is parsed by `PianoPower.cpp` via `McaPump.h`).

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `piano-power-policy` | `0` (seeded desktop `1`) | Active considers 9 V PPS, 12 V fixed PD Buck up to 1.5 A without pump contention, 9 V fixed PD or QC where eligible. `observe` proposes only. |
| `piano-power-cp` | `0` (opt-in) | `1` enables SC8541 2:1 charge pump + parallel Buck (`McaPump.h`) |
| `piano-power-mipps` | permitted unless disabled | `0` disables authentication. Active policy, pump opt-in, keys and adapter admission are all required. |
| `piano-charge-limit` | `0` (unset) | Initial charge limit override (`start` in `PianoPower.cpp`) |
| `piano-port-events` | `1` | Enable port-event trace forwarding; `0` disables (`start` in `PianoPower.cpp`) |
| `piano-battery-percent` | unset (dev-only) | Override reported battery percentage `0..100` (`AppleSmartBattery::apply` in `PowerSource.cpp`) |
| `sm8750-power-fw` | modem partition | Override joined DSP `.mbn` directory via VFS (`start` in `Sm8750Adsp.cpp`) |
| `sm8750-glink-intent-grant` | `1` | Dynamic GLINK intent grant toggle (`gIntentGrant` / `sm8750_adsp_start` in `Sm8750Adsp.cpp`) |

## Charging and diagnostics

Public keyless builds support 5 V, eligible fixed 9/12 V PD, QC, 9 V PPS, charge limits and bypass. The pump defaults off. With active policy, opt-in and source and thermal admission, standard PPS 2:1 has a source budget up to 5000 mA. Only Xiaomi’s proprietary 5 A → 6 A MiPPS extension requires successful private authentication and a compatible adapter for up to 6000 mA. The release builder enforces `PIANO_PUBLIC_PREBUILT=1`, `PIANO_MIPPS_KEYS_MODE=none` and `PIANO_DISABLE_LOCAL_MIPPS_KEYS=1`.

On the keyless `OS4.0.6.0.XPYCN` desktop, `PianoChargePolicy` supervised
`PianoChargePump` with `Present=1`, `Enabled=1`, `Faults=0` and
`HwFaultLatched=0`. Public builds compile out `MiPpsKeys`. The release controls above establish keylessness. Non-public builds publish the count even when zero.
A personal build reported `MiPpsKeys=10`. The property neither measures
charging power nor confirms a 6 A contract.

An owner-managed build can use a regular,
non-symlink `mipps_keys_local.h` in the external `--inputs` directory.
Keep it outside the checkout, SDKs, output and shared compiler cache.
An existing source-local override wins. The builder mounts the external
header read-only for power compilation. Keep all keyed objects, caches,
collections and images private, even when authentication is disabled.

`piano-power-policy=1 piano-power-cp=1` enables pump consideration.
`McaWorker.inc` processes immediately due digest chunks in one bounded
pass until I/O, a wait or completion. The 500 ms command 4/5 settle remains.
Distinguish source budget, negotiated contract, measured input and signed net battery current. The driver may combine Buck and pump readings when qualified. Never add pump ADC a second time. A requested or held limit alone cannot establish actual bypass.

See the [PianoStatus FAQ](../../../docs/FAQ.en.md) for presets and saved settings.

### Troubleshooting Xiaomi 67 W charging (v2.4.5)

1. For an initial 5 V / 3 A request (`rdo=0x1304b12c`), [McaPump.h](McaPump.h) permits one bounded MiPPS authentication probe. Check normal eligibility and fresh, validated fixed 5 V and 9 V offers (100–5000 mA) from the same generation.
2. During voluntary `cc->cv` taper, [ChargePumpSession.c](PianoCharging/PianoPower/ChargePumpSession.c) unloads the parallel buck in stages with guarded 20 mV PPS pullbacks. Thermal protection, faults, disconnects, sleep and mandatory cuts still take effect immediately.
3. On OS4 check for matching ACKs to the `0/500` mA ICL/FCC writes, `ICL == 0` readback and a fresh current sample at `0x20004`. The driver writes FCC (`0x2005`) and skips its unsupported readback.
4. Compare live readings and peaks separately from `LastHealthySwitching`, a retained sample from before regulation. Neither the adapter rating nor a 6000 mA budget proves sustained input.

Host tests passed for #253 and #256. Both await a Xiaomi 67 W hardware retest.

### Policy limits

- `McaPolicy.h` rejects raw `0x2007` values of zero or above 5360. Pack
  FV is (raw + 3600) / 2 mV. Reject either cell above FV + 20 mV or
  at least 4520 mV. At reduced float (raw ≤4520), above FV − 30 mV
  can request thermal bypass. A failed switch or unsettled high voltage
  may inhibit instead. See [thermal thresholds](../../../docs/FAQ.en.md).
- `McaControl.h` can schedule `syncFloor` after a current review finds
  an unexpected idle ICL on `0x2008`. With no owner or pump, `floorSync`
  rereads, only lowers toward 100 mA, confirms and guards retries for 2 s.
  A retained value is never adopted as a verified vote.
- On high-drop cables, PPS requests reserve 200 mV below the nominal
  SC8541 ERRORHI threshold for voltage rebound when the load drops.
  Confirmed high drop latches the conservative voltage ceiling for the
  session independently of the cable current limit.
- `FaultMs` (uptime in milliseconds) and `FaultIbusMa` (zero without ADC)
  retain the last hardware fault snapshot across sessions. Check
  `HwFaultLatched` for the live latch.
- `FirstBusFault` records the initial fault before withdrawal. An eligible
  zero-current reading or a voltage dip during high-voltage settling can trigger one
  supervised 500 mA buck probe after verified rollback, 10 s of backoff and
  three fresh stable reviews. Quiesce invalidates late probe replies. Hard
  and repeated faults stay latched across sleep and transport loss until
  confirmed detach.
- A 5 V sleep handover can fail even at the final ACK if the source
  changes. Preserve pending write identity, wait for dirty and busy
  state to clear, complete rollback and retire without restarting.
  Floor inspection alone does not hold sleep supervision.
- `AdspMetadataSha256` identifies the ADSP metadata. `McaUsbCProbe`
  reports two rounds of read-only GET requests to the USB-C tables.
  `ProfileSource` in `PianoChargePolicy` records `allowlist`,
  `probe-os4` or `none`.
  - Known digests listed in `mca_os4_metadata` take the `allowlist` fast
    path unchanged.
  - Unknown digests remain fail-closed (`State=idle`, `Reason=firmware`,
    `Supervised=0`, `ProfileSource=none`) while the probe is incomplete,
    `ambiguous`, errored or `os3-candidate`. The MCA charging stack
    only implements the OS4 property table, so `os3-candidate` never
    promotes.
  - Two consistent, error-free `os4-candidate` rounds on a fresh,
    connected PD sink snapshot with an empty inbox promote the boot
    session to `probe-os4`, refresh UCSI to fetch `0x21012` (resolving
    `UCSIError=6` into standard or grouped decoding), and enable
    supervised charging with all hardware fault guards intact (including
    `VBUS_ERRORHI`, `HwFaultLatched`, thermal ceilings and MiPPS key
    gating).
  - Once promoted, `probe-os4` persists across unplug/replug, non-PD
    attachments and `s2idle` wake for the same ADSP digest. A clean,
    error-free contradictory round (`os3-candidate`, non-boolean
    `0x21011`, or multi-word `0x21011`) revokes it immediately and locks
    out re-promotion. If active charging, sleep handover, or pump
    ownership is live during revocation, only floor/rollback writes are
    permitted until the hardware returns to the safe floor and
    `Supervised=0`; raises and `McaSource` stay locked out. Transient
    send/timeout/mismatch errors and `0x2100e=3` do not revoke an
    identified boot.
- OS4 `grouped-list` indicates grouped PPS then fixed rows. Distinguish
  `invalid-list` and `rdo-mismatch`. Failed positional decoding revokes
  the mapped selection. Policy can still validate eligible unmapped
  tuples independently. The diagnostic label never authorizes a vote.

## Key Files

- `PianoPower.cpp`, `McaWorker.inc`, `McaControl.h`, `McaPolicy.h`, `McaPump.h`, `McaInput.h`, `McaSource.h` — main service and OS4 charging state machine.
- `AppleSMCBridge.cpp`, `AppleSMCBridge.h`, `SmcChargeLimit.h` — `CHLS`-only AppleSMC endpoint (see [SECURITY.en.md](../../../SECURITY.en.md)).
- `Bq27z561Gauge.h`, `PowerSource.cpp`, `PowerSource.h` — dual-pack gauge and macOS power-source publication.
- `pump/` — `PianoPump.cpp`, `PumpSession.h`, `PumpSleep.h`, `Sc8541Probe.h`, `UsbssSwitch.h`.
- `PianoCharging/` — upstream-imported subtree (`ORIGIN.toml`).
- `protocol/` — `BatteryBattmgr.c/.h`, `BatteryText.h`.
- `Sm8750Power/` — ADSP PAS loader, GLINK, QRTR, port events.

## Host Tests

Registered in `tests/host-tests.toml`: `hid-sensor-host`, `power-battmgr`, `power-wire`, `power-charge`, `power-controls`, `power-smc`, `power-state`, `power-reserve`, `power-telemetry`, `power-source`, `power-piano-charging`, `power-mca`, `power-seam`, `power-ucsi-contract`, `power-ucsi-init`, `adsp-trace`, `adsp-observe`, `adsp-glink-return`, `adsp-port-events`, `adsp-ports`, `power-pen-link`, `power-wake-drain`, `pump-sc8541`, `pump-session`, `pump-cpu-hold`, `pump-usbss`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
