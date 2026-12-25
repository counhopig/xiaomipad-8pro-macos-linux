# Sm8750Sensors

Piano's sensors for native macOS 27: ambient light (reported in lux), the accelerometer (display rotation,
the normal landscape while the keyboard cover is attached), gyroscope, proximity and magnetometer reachable but unused. Every sensor
hangs off the audio DSP's sensor hub (the SSC in `msm/adsp/sensor_pd`), so this is three things on Sm8750Power's running DSP:

- the FastRPC reverse file service the sensor PD needs before it has any sensor (on Ubuntu hexagonrpcd, on Android sensors.qti):
  `fastrpcglink-apps-dsp`, attach to the sensors PD, `adsp_default_listener`, then `adsp_listener_next2` serving read-only `apps_std`
  calls from a pack of this tablet's own registry and configuration (`SensorsRpc.c`, `SensorsPack.c`, `drivers/soc/sensors/make-piano-sensor-pack.py`);
- a QMI client of the hub's sensor client service 400 over Sm8750Power's router: SUID lookups, attributes, streams (`SensorsSsc.c`,
  `SensorsPb.c`);
- the policies: a safety governor that keeps the shared DSP (and its charger firmware) out of harm's way (`SensorsGuard.c`), display
  rotation (`SensorsPolicy.c`), the streams' off/on lifecycle (Sm8750Rotate's `AutoStream.c`, `SensorsStream.c`).

**Status: `piano` desktop builds enable `sm8750-sensors=4` by default (`tools/build`), verified on hardware.** Notification-driven watches use `Sm8750DisplayFollow` (`sm8750-display-power`) and `PianoKeyboard` (`attached` + Hall `hall`) with deadline waits while the display is on (no 4 Hz polling). `sm8750-sensors=1` runs a read-only survey (`PianoPower` health through the guard, FastRPC channel, SNS service, pack on the ESP, SMMU entries, arena address), `=2` serves the pack via FastRPC (arena defaults to the CDSP carveout's sensors slice in `drivers/common/include/Sm8750DspMemory.h`), `=3` reads the SNS sensor list, and `=4` streams ambient light on change and accelerometer at 10 Hz (`sm8750-sensors-lux`, `-light-valid`, `-edge`, `-seq`). Without `sm8750-sensors`, the driver declines in `probe()`. See [docs/ARCHITECTURE.en.md](../../../../docs/ARCHITECTURE.en.md).

| File | What |
|---|---|
| `SensorsPb.c/.h` | protobuf wire format (PaganiSensors, unchanged) |
| `SensorsSsc.c/.h` | QMI frames and the SNS messages of service 400 (PaganiSensors, unchanged) |
| `SensorsRpc.c/.h` | the FastRPC reverse file service, portable over an ops table (PaganiSensors; derived: the guard's admit hook) |
| `SensorsPack.c/.h`, `../make-piano-sensor-pack.py` | the read-only file pack and its builder (piano's archives, no serials, never in a repository) |
| `SensorsFixed.c/.h`, `SensorsOrient.c/.h` | integer float conversions, axis maps, the orientation state machine (PaganiSensors, unchanged) |
| `Sm8750Sensors.cpp` | the kext: two threads, Sm8750Power's contract (channel, QRTR port, health, quiet), the pack, the arena, the SMMU streams, the properties |
| `SensorsGuard.c/.h`, `SensorsHealth.h` | new: when the client may act at all (charger first, tokens, backoff, one strike on any DSP trouble); Sm8750Power's report as its input |
| `SensorsClient.c/.h` | new: level 3's SNS client on one QRTR port (SUID lookups, attributes) |
| `SensorsStream.c/.h` | new: level 4's streams, each on its own QRTR port: the requests (514 / 513 / 10), the reports (1025, 768, 130), Sm8750Rotate's AutoStream rules and lux reports, the outputs, the sleep and strike teardown, a rate-limited log |
| `SensorsLoad.c/.h` | new: the pack read whole from the ESP and checked (uses the shared FAT reader in `drivers/common/fat/`) |
| `SensorsAddon.c/.h` | the pack carried by a RAM test image (`SM8750_SENSOR_PACK`): UniXNU's boot addon container in DarwinBoot's `GpuAddon` slot and its checked reader |
| `SmmuStream.h` | namespace-aliasing shim to `drivers/common/smmu/Sm8750SmmuStream.h` for the sensors PD's four stream ids |
| `SensorsPolicy.c/.h` | new: piano's facts, panel edge and rotation with the cover lock |
| `tests/` | `run-host-tests.py`: PaganiSensors' wire/fixed/orient/rpc tests, the pack tool, `piano_board.c` (guard, policy, cross-checks against libqmi, libssc, Linux fastrpc.c and qualcomm/fastrpc), `streams.c` (level 4 against a simulated hub sending the service's message shapes), `addon.c` (the RAM image's carrier), the kernel's no-FP/no-libc compile |

Build: `tools/build` (`boards/piano/kc-modules.txt`). Host tests: registered in `tests/host-tests.toml` (`sensors-lifecycle`, `sensors-rotation`, `sensors-als-stream`, `sensors-condition-watch`, `sensors-core-host`, `sensors-board-compat`, ASan/UBSan, synthetic inputs only). The pack holds a unit's calibration: build it only from the owner's own tablet (see `tools/installer/sensors.py`); it is never committed. Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
