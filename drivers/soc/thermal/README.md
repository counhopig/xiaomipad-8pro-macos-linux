<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Thermal (`drivers/soc/thermal`)

CPU/GPU/DDR thermal governor, SCMI cpufreq controller, and PMIC/TSENS monitoring for SM8750 (`piano`).

## Role

- Implements symmetric CPU cpufreq rate limiting (`Governor.h`, `Scmi.h`) while preserving `UTIL_EST` across preemptions.
- Aggregates split-BCM DDR bandwidth votes (`Sm8750BandwidthVotes`, with `idle_ddr_level = 5` in `boards/piano/board.toml`).
- Defaults to `allClusters = 0` (`Sm8750Thermal.cpp:51`), locking utility/background thread groups onto the 6-core cluster to avoid 105 °C spikes while supporting macOS Low Power Mode caps.
- Bridges junction/skin temperatures (`PmicAdc.h`, `Thermistor.h`) to macOS thermal notifications and exposes sysctls (`cpu_mode`, `all_clusters`, caps/fixed overrides).

## Runtime Controls

- `cpuMode` defaults to `2` (`0..2`).
- `allClusters` defaults to `0` (`0` restricts utility/background groups to the 6-core cluster; `1` allows all clusters).
- `fixed0`/`fixed1`/`cap0`/`cap1` default to `0` (uncapped/unpinned).

## Key Files

- `Sm8750Thermal.cpp`, `ThermalServiceStart.inc`, `SchedulerCallbacks.inc` — kext entry and scheduler hooks.
- `Governor.h`, `ThermalEnvelope.h`, `Scmi.h`, `PmicAdc.h`, `Thermistor.h`, `PianoThermalBoard.h` — control loop and sensor decoding.
- `board-header.py` — generates board constants from `boards/piano/board.toml`.

## Host Tests

Registered in `tests/host-tests.toml`: `gpu-opp-policy`, `thermal-channels`, `thermal-envelope-governor`, `menubar-thermal-keys`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
