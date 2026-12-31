<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

# Xiaomi Pad 8 Pro camera

See [piano integration](INTEGRATION.en.md) for the S5KJN1 and OV32D40 driver, build and tests. The piano kext excludes SmartSens capture.

## SmartSens reference

`SmartSens.h` handles SC1300CS and SC820CS power, identification, full and binned modes, exposure and gain. Supply device-tree data via `BoardSensor` and bus, reset, MCLK and rail operations via `Ops`. Serialize entire sessions across both sensors.

`phyRear`, `phyFront` and `phyPll` are shared PHY supplies; the module never forwards their disable votes to hardware. Sensor supplies are enabled DOVDD → DVDD → AVDD and withdrawn in reverse. `Ops::vote` must withdraw only this driver's vote.

`CameraPreview.h` reuses the software ISP to demosaic RAW10 according to its Bayer phase, subtract the caller's black level, then rotate the image 180 degrees and emit BGRA. Sensor configuration retains the native readout (BGGR, no mirror or flip). The output ABI must report BGGR and black level 64, avoiding a second rotation.

`camera_host.cpp` covers L1–L4, full readout, failure shutdown, shared-rail retention, SMMU write locking and UserClient frame leases. `camera_sensor_host.cpp` separately validates sensor tables, gain encoding, Bayer phase and rotation.

`CameraIsp.h` and `Sm8750CameraABI.h` originate from UniXNU under BSD-2-Clause-Patent; see `LICENSE` for the copyright notice. SmartSens register data and control encoding retain GPL-2.0-only and the Linux sources' original attribution; these files must not be relabeled BSD.
