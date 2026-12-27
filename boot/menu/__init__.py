# SPDX-License-Identifier: BSD-2-Clause-Patent
"""UEFI boot menu configuration generation and updates for unixnu.toml."""

from .config import (
    DEFAULT_FALLBACK_TIMEOUT,
    DEFAULT_MULTI_TIMEOUT,
    INSTALLER_FILES,
    LAYOUTS,
    SYSTEM_ORDER,
    LinuxEntry,
    MacosEntry,
    generate_unixnu_toml,
    installer_directory,
    installer_paths,
    lock_menu,
    menu_document,
    parse_unixnu_toml,
    set_default_system,
    set_installer,
)

__all__ = [
    "DEFAULT_FALLBACK_TIMEOUT",
    "DEFAULT_MULTI_TIMEOUT",
    "INSTALLER_FILES",
    "LAYOUTS",
    "SYSTEM_ORDER",
    "LinuxEntry",
    "MacosEntry",
    "generate_unixnu_toml",
    "installer_directory",
    "installer_paths",
    "lock_menu",
    "menu_document",
    "parse_unixnu_toml",
    "set_default_system",
    "set_installer",
]
