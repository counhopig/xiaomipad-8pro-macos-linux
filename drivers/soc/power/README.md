<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoPower (`drivers/soc/power`)

Battery, HyperOS 4 fast charging, hardware smart power-path bypass, UCSI Type-C coordinator, ADSP/GLINK transport, and AppleSMC `CHLS` charge-limit endpoint for Xiaomi Pad 8 Pro (`piano`).

## Role

- Brings up the ADSP subsystem, GLINK/QRTR router, dual BQ27Z561 gauges, and Xiaomi MCA charging interface (`Sm8750Power/Sm8750Adsp.cpp`, `PianoPower.cpp`).
- Runs the HyperOS 4 fast-charging engine (`McaPolicy.h`, `McaControl.h`, `McaPump.h`, `McaWorker.inc`), including OS4 `0x2003` smart power-path bypass and autonomous sleep 5 V Buck handover (IORegistry property `McaSleepHandover`, `serviceControl` in `McaWorker.inc`).
- Coordinates the opt-in SC8541 2:1 direct charge pump (`pump/`, `PumpSleep.h`).
- Serves the minimal `AppleSMC` / `AppleSMCClient` `CHLS` charge-limit endpoint (`AppleSMCBridge.cpp`, `SmcChargeLimit.h`) and publishes `NotChargingReason` bit 24 while holding at the limit.
- Owns the UCSI mailbox and publishes locked snapshots (`drivers/common/include/Sm8750UsbcContract.h`) consumed by `Sm8750UsbHost` and `Sm8750Dwc3`.

## Boot Arguments & Defaults

`PianoAdsp` (`PianoAdsp::start` in `drivers/soc/adsp/PianoAdsp.cpp`) calls `sm8750_adsp_start()` unconditionally; there is no `sm8750-power` gate, and `sm8750-power-stop` / `sm8750-power-delay` are not parsed (`gKnobs` in `Sm8750Adsp.cpp` is fixed at `{0, 0, 1, 1, 0, 0, 0}`). `pump/PianoPump.cpp` parses no boot arguments directly (`piano-power-cp=1` is parsed by `PianoPower.cpp` via `McaPump.h`).

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `piano-power-policy` | `0` (`1` on desktop via `tools/build`) | `1` active 9 V PPS/Fixed PD + OS4 `0x2003` bypass, `observe` read-only proposals, `0` off (`McaPolicy.h`) |
| `piano-power-cp` | `0` (opt-in) | `1` enables SC8541 2:1 charge pump + parallel Buck (`McaPump.h`) |
| `piano-power-mipps` | enabled with policy | `0` disables MiPPS auth (`McaPump.h`; optional local untracked `mipps_keys_local.h`) |
| `piano-charge-limit` | `0` (unset) | Initial charge limit override (`start` in `PianoPower.cpp`) |
| `piano-port-events` | `1` | Enable port-event trace forwarding; `0` disables (`start` in `PianoPower.cpp`) |
| `piano-battery-percent` | unset (dev-only) | Override reported battery percentage `0..100` (`AppleSmartBattery::apply` in `PowerSource.cpp`) |
| `sm8750-power-fw` | modem partition | Override joined DSP `.mbn` directory via VFS (`start` in `Sm8750Adsp.cpp`) |
| `sm8750-glink-intent-grant` | `1` | Dynamic GLINK intent grant toggle (`gIntentGrant` / `sm8750_adsp_start` in `Sm8750Adsp.cpp`) |

## Key Files

- `PianoPower.cpp`, `McaWorker.inc`, `McaControl.h`, `McaPolicy.h`, `McaPump.h`, `McaInput.h`, `McaSource.h` — main service and OS4 charging state machine.
- `AppleSMCBridge.cpp`, `AppleSMCBridge.h`, `SmcChargeLimit.h` — `CHLS`-only AppleSMC endpoint (see [SECURITY.en.md](../../../SECURITY.en.md)).
- `Bq27z561Gauge.h`, `PowerSource.cpp`, `PowerSource.h` — dual-pack gauge and macOS power-source publication.
- `pump/` — `PianoPump.cpp`, `PumpSession.h`, `PumpSleep.h`, `Sc8541Probe.h`, `UsbssSwitch.h`.
- `PianoCharging/` — upstream-imported subtree (`ORIGIN.toml`).
- `protocol/` — `BatteryBattmgr.c/.h`, `BatteryText.h`.
- `Sm8750Power/` — ADSP PAS loader, GLINK, QRTR, port events.

## Host Tests

Registered in `tests/host-tests.toml`: `power-battmgr`, `power-wire`, `power-charge`, `power-controls`, `power-smc`, `power-state`, `power-reserve`, `power-telemetry`, `power-source`, `power-piano-charging`, `power-mca`, `power-seam`, `power-ucsi-contract`, `power-ucsi-init`, `adsp-trace`, `adsp-observe`, `adsp-glink-return`, `adsp-port-events`, `adsp-ports`, `power-pen-link`, `power-wake-drain`, `pump-sc8541`, `pump-session`, `pump-cpu-hold`, `pump-usbss`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
