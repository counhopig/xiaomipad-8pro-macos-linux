<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# PianoIR (`drivers/board/piano/ir`)

Active read-only infrared GPIO29 / SPI15 survey stub for Xiaomi Pad 8 Pro (`piano`).

## Active Driver vs. Upstream Reference

- **Active driver (`PianoIR.cpp`, 103 lines):** off by default. When booted with a single `piano-ir=1` argument, publishes `PianoIR/BootIRSurvey` once (recording GPIO29 output/pad/latch low state, raw GCC branches, and `CLK_SEL 0`). Performs no IR transmission and no active frequency measurement.
- **Upstream reference (`upstream/PianoIR/`):** imported verbatim under `upstream/ORIGIN.toml`. Its `README.md` reflects the upstream repository (including `piano-ir-gpi=1` and legacy `docs/drivers/ir.md` / `tooling/` / `package/` paths) and does **not** describe the active `PianoIR.cpp` stub in this repository.

## Host Tests

Registered in `tests/host-tests.toml`: `piano-ir-survey`.

See [docs/ARCHITECTURE.en.md](../../../../docs/ARCHITECTURE.en.md) for system context.
