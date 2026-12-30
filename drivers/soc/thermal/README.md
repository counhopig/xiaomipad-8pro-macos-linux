<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Thermal (`drivers/soc/thermal`)

CPU/GPU/DDR thermal governor, SCMI cpufreq controller, and PMIC/TSENS monitoring for SM8750 (`piano`).

## Role

- Implements symmetric CPU cpufreq rate limiting (`Governor.h`, `Scmi.h`) while preserving `UTIL_EST` across preemptions.
- A new thread starts at half the current capacity. Only sleep decays its frequency-invariant estimate. Ordinary scheduler changes wait 1 ms between writes, or 2 ms for adjacent levels. A full 10 ms busy interval requests the fastest permitted level. Saturation and final idle bypass these extra delays while respecting firmware timing.
- Active HID reports accepted by macOS renew a 50 ms Perf floor. Prime requires eligible running work. IORegistry reports arrivals and accepted hints in touch, keyboard, pointer, button order (`cpu-input-arrivals`, `cpu-input-accepted`), cumulative requested window coverage including future time (`cpu-input-window-ms`), and immediate level increases in Perf, Prime order (`cpu-input-rises`).
- Reports per-domain frequency-derived bandwidth through the `drivers/common/include/Sm8750Bandwidth.h` API. The shared [Sm8750BandwidthVotes.h](../gpu/Sm8750Gpu/adreno830/platform/sm8750/Sm8750BandwidthVotes.h#L50-L58) aggregator sums average rates with saturation and takes the highest peak subject to a floor. GPU memory settings in board.toml do not specify an idle DDR level.
- Defaults to `allClusters = 0` (anonymous-namespace `allClusters` in `Sm8750Thermal.cpp`), locking utility/background thread groups onto the 6-core cluster to mitigate thermal spikes while supporting macOS Low Power Mode caps.
- Bridges junction/skin temperatures (`PmicAdc.h`, `Thermistor.h`) to macOS thermal notifications and exposes sysctls under `kern.piano_cpu.*` (`mode`, `all_clusters`, `fixed0_khz`, `fixed1_khz`, `cap0_khz`, `cap1_khz`, `boot_cap_sec`; registered via `CPU_CTL` and `controls[]` in `Sm8750Thermal.cpp`).
- `Sm8750ThermalHidService` in `Sm8750ThermalHid.h` exposes two CPU cluster temperatures and GPU temperature (°C). TSENS properties are in tenths of a degree. Missing samples are withdrawn even if policy retains a peak. Governor limits cannot guarantee a temperature ceiling.

## Runtime Controls

- `kern.piano_cpu.mode` (`cpuMode`) defaults to `2` (`0..2`).
- `kern.piano_cpu.all_clusters` (`allClusters`) defaults to `0` (`0` restricts utility/background groups to the 6-core cluster; `1` allows all clusters).
- `sm8750-boot-cap-sec` sets the initial `kern.piano_cpu.boot_cap_sec` (default 90 seconds of kernel uptime, maximum 180, zero disables). The boot argument is read as a signed 64-bit value. Negative arguments select the default, while negative sysctl writes are rejected. Both clamp larger values to 180. From attach until expiry, Perf and Prime are capped at 2400000 and 2438400 kHz. The 100 ms poll applies changes. IORegistry exposes `attach-uptime-ms` and `boot-cap-active`.
- CPU sensors trim one turbo level per rising 250 ms sample from 90 °C to below 94 °C. The first valid reading at or above 94 °C bypasses the passive timer and caps the cluster at its efficiency knee (Perf state 5, Prime state 9 on the 16-level tables). This soft vote alone reports Fair. Falling samples below 94 °C relax one step at a time. Below 82 °C the trip clears and any remaining steps unwind one per poll, even at a steady temperature. The 118 °C passive trip retains the full range. Only thermal votes affect `cpu-speed-limit` and thermal pressure.
- Zero `fixed0_khz` or `fixed1_khz` in fixed mode requests maximum subject to ceilings. Zero `cap0_khz` or `cap1_khz` adds no user ceiling.

## Key Files

- `Sm8750Thermal.cpp`, `ThermalServiceStart.inc`, `SchedulerCallbacks.inc` — kext entry and scheduler hooks.
- `Governor.h`, `ThermalEnvelope.h`, `Scmi.h`, `PmicAdc.h`, `Thermistor.h`, `PianoThermalBoard.h` — control loop and sensor decoding.
- `board-header.py` — generates board constants from `boards/piano/board.toml`.

## Host Tests

Registered in `tests/host-tests.toml`: `hid-sensor-host`, `gpu-opp-policy`, `thermal-channels`, `thermal-envelope-governor`, `menubar-thermal-keys`.

See [docs/ARCHITECTURE.en.md](../../../docs/ARCHITECTURE.en.md) for system context.
