// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8750 TLMM register window and the piano panel's active-low reset line (TLMM GPIO98,
// linux-sm8750 sm8750-xiaomi-piano.dts panel reset-gpios; shared with the touch die).
#define PIANO_PANEL_GPIO_CFG (0x0f100000UL + 98 * 0x1000)
