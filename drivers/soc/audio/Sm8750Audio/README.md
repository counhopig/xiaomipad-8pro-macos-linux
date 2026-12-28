# Sm8750Audio

The parts PianoAudio and PianoAudioOutput build from (`drivers/soc/audio/compile.py`, `drivers/soc/audio-output/compile.py`).

With keyless Option A, `PianoAmps` reads the owner’s `fs19xx.fsm` from
`EFI/DARWIN/firmware/current/`, checking the original pin or the length and
SHA-256 in `COMPLETE`. The OS4 desktop reported `PlaybackAmplifiers=ready`
with four FS19xx amplifiers and the ADSP. Per-channel localization still
needs a separate test.

| File | What |
|---|---|
| `Sm8750AudioDevice.cpp`, `AudioPcm.h` | the Speaker and the Mic as IOAudio2Devices for the HAL, and the PCM transport they run on |
| `AudioControl.h`, `AudioControlNotification.h`, `AudioLevelDictionary.h`, `AudioCapture.h`, `AudioTiming.h` | the devices' controls, level maps, the Mic's gain map and the batching |
| `Sm8750Gpr.{h,c}` | the GPR packet codec |
| `Sm8750AudioReach.{h,c}` | the APM/PRM packets: graphs, clocks, memory map, write/read, answers |
| `AudioSequence.{h,c}` | one DSP command at a time with its answer checked, the reverse unwind, the period pump |
| `BitI2c.h` | the software I2C master |
| `tests/` | host tests of the codecs, the sequencer, the controls and the timing |

Sources and licences: `UPSTREAM`, `LICENSE`.
