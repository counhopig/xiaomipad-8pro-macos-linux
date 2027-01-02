# Sm8750Sensors

Piano's sensors for native macOS 27: ambient light (reported in lux), the accelerometer (display rotation,
the normal landscape while the keyboard cover is attached), gyroscope, proximity and magnetometer reachable but unused. Every sensor
hangs off the audio DSP's sensor hub (the SSC in `msm/adsp/sensor_pd`), so this is three things on PianoAdsp's running DSP:

- the FastRPC reverse file service the sensor PD needs before it has any sensor (on Ubuntu hexagonrpcd, on Android sensors.qti):
  `fastrpcglink-apps-dsp`, attach to the sensors PD, `adsp_default_listener`, then `adsp_listener_next2` serving read-only `apps_std`
  calls from a pack of this tablet's own registry and configuration (`SensorsRpc.c`, `SensorsPack.c`, `drivers/soc/sensors/make-piano-sensor-pack.py`);
- a QMI client of the hub's sensor client service 400 over PianoAdsp's router: SUID lookups, attributes, streams (`SensorsSsc.c`,
  `SensorsPb.c`);
- the policies: a safety governor that keeps the shared DSP (and its charger firmware) out of harm's way (`SensorsGuard.c`), display
  rotation (`SensorsPolicy.c`), the streams' off/on lifecycle (Sm8750Rotate's `AutoStream.c`, `SensorsStream.c`).

Desktop level `sm8750-sensors=4` checks PianoPower health and watches `piano-keyboard-attached` and `piano-keyboard-hall`. Display off blocks both streams. ALS needs an open client and an open lid. Acceleration needs a consumer and normally stops with the cover attached. Notifications drive updates. Backstops are 250 ms while settling and 1000 ms once settled, shortened by deadlines.

Desktop seeds `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`. Check rotation lock independently from cover and lid. On the BOE `OS4.0.6.0.XPYCN` tablet the driver loaded a 318-entry, 338,483-byte pack from the ESP. The owner confirmed live `Sm8750AlsService` readings, automatic brightness and four-way gravity rotation that pauses when the cover is attached.

Host capture reads `persist.tar`, SoC attributes and, when available, `rom.tar`. Only without a ROM archive does it use a user-created local alias directory at `firmware/vendor/piano/sensors/` (not tracked in this repository; `sns_reg.conf`, `config/`, `odm-config/`). The OS3.0.303.0.WPYCNXM profile pins **66 records across ODM and vendor**. Distinguish plural `/odm/etc/sensors/config/json.lst` and `sns_reg_config` from legacy singular `/odm/etc/sensor/config/json_list`. On a validated live `rom.tar` only, specific file-set, length or digest mismatches trigger a notice and a retry without the reference manifest. Local aliases get no automatic exception.

Tablet operations require a bound pack or validated live capture. A conflicting pack can require host recovery. Authorized host `update --execute` checks `EFI/UniXNU/piano-sensors.pack` independently even with unchanged `BOOT.BIN`. Capture failure warns and preserves the old file. Keep the sidecar, `.PREV` and temporary files through interrupted readback. The explicit host exception `--allow-unpinned-rom-sensors` retains path, type and size limits. See [upgrade and recovery](../../../../docs/INSTALL.en.md#upgrade).

| File | What |
|---|---|
| `SensorsPb.c/.h` | protobuf wire format (PaganiSensors, unchanged) |
| `SensorsSsc.c/.h` | QMI frames and the SNS messages of service 400 (PaganiSensors, unchanged) |
| `SensorsRpc.c/.h` | the FastRPC reverse file service, portable over an ops table (PaganiSensors; derived: the guard's admit hook) |
| `SensorsPack.c/.h`, `../make-piano-sensor-pack.py` | Read-only owner pack and builder. Keep calibration and identifying data private. |
| `SensorsFixed.c/.h`, `SensorsOrient.c/.h` | integer float conversions, axis maps, the orientation state machine (PaganiSensors, unchanged) |
| `Sm8750Sensors.cpp` | the kext: two threads, the retained Sm8750 contract (channel, QRTR port, health, quiet), the pack, the arena, the SMMU streams, the properties |
| `SensorsGuard.c/.h`, `SensorsHealth.h` | new: when the client may act at all (charger first, tokens, backoff, one strike on any DSP trouble); Sm8750Power's report as its input |
| `SensorsClient.c/.h` | new: level 3's SNS client on one QRTR port (SUID lookups, attributes) |
| `SensorsStream.c/.h` | new: level 4's streams, each on its own QRTR port: the requests (514 / 513 / 10), the reports (1025, 768, 130), Sm8750Rotate's AutoStream rules and lux reports, the outputs, the sleep and strike teardown, a rate-limited log |
| `SensorsLoad.c/.h` | new: the pack read whole from the ESP and checked (uses the shared FAT reader in `drivers/common/fat/`) |
| `SensorsAddon.c/.h` | the pack carried by a RAM test image (`SM8750_SENSOR_PACK`): UniXNU's boot addon container in DarwinBoot's `GpuAddon` slot and its checked reader |
| `SmmuStream.h` | namespace-aliasing shim to `drivers/common/smmu/Sm8750SmmuStream.h` for the sensors PD's four stream ids |
| `SensorsPolicy.c/.h` | new: piano's facts, panel edge and rotation with the cover lock |
| `tests/` | `run-host-tests.py`: PaganiSensors' wire/fixed/orient/rpc tests, the pack tool, `piano_board.c` (guard, policy, cross-checks against libqmi, libssc, Linux fastrpc.c and qualcomm/fastrpc), `streams.c` (level 4 against a simulated hub sending the service's message shapes), `addon.c` (the RAM image's carrier), the kernel's no-FP/no-libc compile |

Build: `tools/build` (`boards/piano/kc-modules.txt`). Host tests: registered in `tests/host-tests.toml` (`sensors-lifecycle`, `sensors-rotation`, `sensors-als-stream`, `sensors-condition-watch`, `sensors-core-host`, `sensors-board-compat`, ASan/UBSan, synthetic inputs only). The pack holds a unit's calibration: build it only from the owner's own tablet (see `tools/installer/sensors.py`); it is never committed. Sources and licences: `UPSTREAM`, `LICENSE` (BSD-2-Clause-Patent).
