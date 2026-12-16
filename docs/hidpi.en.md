<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Xiaomi Pad 8 Pro · HiDPI

[中文](hidpi.md) · [Build](BUILD.en.md)

The built-in panel has 3200 × 2136 pixels. These are the modes requested by the display override. macOS may show a subset in System Settings → Displays.

| Scale | Logical desktop | 2× backing buffer |
|---:|---:|---:|
| 150% | 2133 × 1424 | 4266 × 2848 |
| 175% | 1829 × 1221 | 3658 × 2442 |
| 200% | 1600 × 1068 | 3200 × 2136 |
| 225% | 1422 × 949 | 2844 × 1898 |
| 250% | 1280 × 854 | 2560 × 1708 |

At 200% the backing buffer matches the physical panel. [desktop.py](../tools/build-support/desktop.py) generates the override from the panel dimensions and scale list in [board.toml](../boards/piano/board.toml). When reporting clipping or seams, include the active mode, panel type and a photo alongside a screenshot.
