<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Thermal (`drivers/soc/thermal`)

CPU/GPU/DDR thermal governor, SCMI cpufreq controller, and PMIC/TSENS monitoring for SM8750 (`piano`).

## Role

- Implements symmetric CPU cpufreq rate limiting (`Governor.h`, `Scmi.h`) while preserving `UTIL_EST` across preemptions.
- Aggregates split-BCM DDR bandwidth votes via `drivers/common/include/Sm8750Bandwidth.h` (`Sm8750BandwidthVotes` lives in `drivers/soc/gpu/Sm8750Gpu/adreno830/platform/sm8750/Sm8750BandwidthVotes.h`, with `idle_ddr_level = 5` in `boards/piano/board.toml`).
- Defaults to `allClusters = 0` (anonymous-namespace `allClusters` in `Sm8750Thermal.cpp`), locking utility/background thread groups onto the 6-core cluster to avoid 105 °C spikes while supporting macOS Low Power Mode caps.
- Bridges junction/skin temperatures (`PmicAdc.h`, `Thermistor.h`) to macOS thermal notifications and exposes sysctls under `kern.piano_cpu.*` (`mode`, `all_clusters`, `fixed0_khz`, `fixed1_khz`, `cap0_khz`, `cap1_khz`; registered via `CPU_CTL` and `controls[]` in `Sm8750Thermal.cpp`).

## Runtime Controls

- `kern.piano_cpu.mode` (`cpuMode`) defaults to `2` (`0..2`).
- `kern.piano_cpu.all_clusters` (`allClusters`) defaults to `0` (`0` restricts utility/background groups to the 6-core cluster; `1` allows all clusters).
- `kern.piano_cpu.fixed0_khz`, `fixed1_khz`, `cap0_khz`, and `cap1_khz` default to `0` (uncapped/unpinned).

## Key Files

- `Sm8750Thermal.cpp`, `ThermalServiceStart.inc`, `SchedulerCallbacks.inc` — kext entry and scheduler hooks.
- `Governor.h`, `ThermalEnvelope.h`, `Scmi.h`, `PmicAdc.h`, `Thermistor.h`, `PianoThermalBoard.h` — control loop and sensor decoding.
- `board-header.py` — generates board constants from `boards/piano/board.toml`.

## Host Tests

Registered in `tests/host-tests.toml`: `gpu-opp-policy`, `thermal-channels`, `thermal-envelope-governor`, `menubar-thermal-keys`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
