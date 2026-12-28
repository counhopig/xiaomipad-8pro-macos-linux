<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoTouch (`drivers/board/piano/touch`)

Novatek NT36532E touchscreen driver for Xiaomi Pad 8 Pro (`piano`), supporting dual BOE/CSOT panel detection via GPIO100 and pure native direct multi-touch.

## Role

- Communicates over SPI2 GENI at `19.2 MHz` by default (`piano-touch-khz=19200`), falling back to bit-banged GPIO SPI on the same pins under default `piano-touch-bus=0` if GENI fails.
- Select BOE or CSOT firmware by GPIO100. Public prebuilt drivers omit embedded images and load the matching owner file from `EFI/DARWIN/firmware/current/` after checking size and SHA-256. Downloads use HW-CRC. BOE 0x13 was observed. CSOT and the RAM installer’s separate THP path require device validation.
- Routes 1–10 fingers directly through `PianoTouchScreen` by default (`piano-touch-mt=0`, skipping legacy `PianoTouchHID` when `piano-touch-native=1`), triggers GPU slumber pre-wake (`PianoGpuBoost.h`) before `handleReport()`, and binds `displayUUID` via `NativeGopDisplay` publish notifications (`TouchDisplaySync.h`).

## Key Boot Arguments & Defaults

| Boot arg | Default | Purpose |
| --- | --- | --- |
| `piano-touch` | `2` | Bring-up level |
| `piano-touch-bus` | `0` (`0..2`) | Bus selection (`0` allows GENI → GPIO fallback) |
| `piano-touch-khz` | `19200` (`1000..19200`) | GENI SPI clock (`9600` manual rollback) |
| `piano-touch-irq` | `1` | Event-driven IRQ mode (`0` polled fallback) |
| `piano-touch-native` | `1` (`0..2`) | Native direct multi-touch screen device |
| `piano-touch-mt` | `0` | `1` opt-in legacy virtual multitouch trackpad |
| `piano-touch-flip` | Automatic when absent, desktop `2` | Correct the panel Y axis before applying rotation |
| `piano-touch-rotate` | Receiver `0` when absent, desktop `1` | Follow display rotation, latching coordinates at touch-down |
| `piano-touch-stylus` | `0` | Optional stylus telemetry (no HID pen published) |

## Key Files

- `PianoTouch.cpp`, `Nt36532.h`, `GeniSpi.c/.h`, `Se2Bus.h`, `SmmuStream.h` — controller and SPI transport.
- `TouchNative.h`, `TouchScreenHid.h`, `TouchMt.h`, `MtHid.h`, `TouchHid.h`, `TouchGesture.h`, `TouchTrack.h`, `TouchRotation.h` — input pipeline.
- `TouchDisplaySync.h`, `TouchPower.h`, `TouchPace.h`, `PianoGpuBoost.h` — display sync, PM, and GPU pre-wake.

## Host Tests

Registered in `tests/host-tests.toml`: `piano-touch-display-sync`, `piano-touch`.

Desktop sets `sm8750-sensors=4 sm8750-rotate=3 piano-touch-flip=2 piano-touch-rotate=1`. Check the owner’s sensor pack, rotation lock, keyboard cover and Hall state. Four orientations and touch alignment await v2.0.0 tablet testing.

See [docs/ARCHITECTURE.en.md](../../../../docs/ARCHITECTURE.en.md) for system context.
