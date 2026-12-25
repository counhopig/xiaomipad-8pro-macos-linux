<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoPower (`drivers/soc/power`)

Battery, HyperOS 4 fast charging, hardware smart power-path bypass, UCSI Type-C coordinator, ADSP/GLINK transport, and AppleSMC `CHLS` charge-limit endpoint for Xiaomi Pad 8 Pro (`piano`).

## Role

- Brings up the ADSP subsystem, GLINK/QRTR router, dual BQ27Z561 gauges, and Xiaomi MCA charging interface (`Sm8750Power/Sm8750Adsp.cpp`, `PianoPower.cpp`).
- Runs the HyperOS 4 fast-charging engine (`McaPolicy.h`, `McaControl.h`, `McaPump.h`, `McaWorker.inc`), including OS4 `0x2003` smart power-path bypass and autonomous sleep 5 V Buck handover (`McaSleepHandover`).
- Coordinates the opt-in SC8541 2:1 direct charge pump (`pump/`, `PumpSleep.h`).
- Serves the minimal `AppleSMC` / `AppleSMCClient` `CHLS` charge-limit endpoint (`AppleSMCBridge.cpp`, `SmcChargeLimit.h`) and publishes `NotChargingReason` bit 24 while holding at the limit.
- Owns the UCSI mailbox and publishes locked snapshots (`Sm8750UsbcContract.h`) consumed by `Sm8750UsbHost` and `Sm8750Dwc3`.

## Boot Arguments & Defaults

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `sm8750-power` | `2` (desktop via `tools/build`) | `1` read-only ADSP survey, `2` full bring-up |
| `piano-power-policy` | `1` (desktop) | `1` active 9 V PPS/Fixed PD + OS4 `0x2003` bypass, `observe` read-only proposals, `0` off |
| `piano-power-cp` | `0` (opt-in) | `1` enables SC8541 2:1 charge pump + parallel Buck |
| `piano-power-mipps` | enabled with policy | `0` disables MiPPS auth (optional local untracked `mipps_keys_local.h`) |
| `piano-charge-limit` | unset | Initial charge limit override |
| `piano-port-events` | `0` | Enable port-event trace forwarding |
| `sm8750-power-fw` | modem partition | Override joined DSP `.mbn` directory via VFS |
| `sm8750-power-stop` / `sm8750-power-delay` | unset / `30` | Stop before step `N` / delay bring-up by `S` seconds |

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
