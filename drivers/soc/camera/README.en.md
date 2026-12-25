<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
[中文](README.md)

# SmartSens camera components (legacy/reference only)

> Xiaomi Pad 8 Pro (`piano`) uses **S5KJN1 + OV32D40**; see [INTEGRATION.en.md](INTEGRATION.en.md) for the active driver. This page documents only the retained SmartSens reference components.

`SmartSens.h` provides power sequencing, chip identification, full-size and binned register sequences, exposure/gain and shutdown for SC1300CS and SC820CS. The hardware adapter supplies device-tree parameters through `BoardSensor` and implements bus, reset, MCLK and rail votes through `Ops`. The caller must serialize the entire session across both sensors, not just individual register accesses.

`phyRear`, `phyFront` and `phyPll` are shared PHY supplies; the module never forwards their disable votes to hardware. Sensor supplies are enabled DOVDD → DVDD → AVDD and withdrawn in reverse. `Ops::vote` must withdraw only this driver's vote.

`CameraPreview.h` reuses the software ISP to demosaic RAW10 according to its Bayer phase, subtract the caller's black level, then rotate the image 180 degrees and emit BGRA. Sensor configuration retains the native readout (BGGR, no mirror or flip). The output ABI must report BGGR and black level 64, avoiding a second rotation.

The piano kext is built by `build-kext.py` from `piano/PianoCamera/Sm8750CameraPiano.cpp` (against `piano/PianoCamera/CameraStream.h`), which carries the OV32D40/S5KJN1 live preview paths and DMA fault quarantine. The top-level directory keeps the separate SmartSens tables, software ISP simulator, and read-only survey reference (see [INTEGRATION.en.md](INTEGRATION.en.md)); its SmartSens capture path is excluded from the piano kext build.

`camera_host.cpp` covers L1–L4, full readout, failure shutdown, shared-rail retention, SMMU write locking and UserClient frame leases. `camera_sensor_host.cpp` separately validates sensor tables, gain encoding, Bayer phase and rotation.

```sh
make -j4 test OUT=/path/to/output PACKAGE=/path/to/pinned/package BOARD=/path/to/board.toml
```

`CameraIsp.h` and `Sm8750CameraABI.h` originate from UniXNU under BSD-2-Clause-Patent; see `LICENSE` for the copyright notice. SmartSens register data and control encoding retain GPL-2.0-only and the Linux sources' original attribution; these files must not be relabeled BSD.
