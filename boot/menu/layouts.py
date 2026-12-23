# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Shared OS layout and partition-label definitions for the boot menu and installer."""

SYSTEM_ORDER = ("macos", "linux", "android")
LAYOUTS = {
    "macos": ("macos",),
    "android-macos": ("macos", "android"),
    "linux-macos": ("macos", "linux"),
    "android-linux-macos": ("macos", "linux", "android"),
}
ESP_NAME = "macos_esp"
NVRAM_NAME = "macos_nvram"
LINUX_ROOTFS_NAME = "linux_rootfs"
MACOS_NAME = "macos"
