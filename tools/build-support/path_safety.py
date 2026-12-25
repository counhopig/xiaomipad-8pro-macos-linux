# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Shared manifest path-safety helpers used by product_cache.py and release_manifest.py."""


def has_control_chars(value):
    return any(ord(ch) < 0x20 or ord(ch) == 0x7f for ch in value)


def safe_rel_parts(rel):
    """Split a manifest-relative POSIX path, rejecting absolute paths, backslashes, control chars, or traversal."""
    if (not isinstance(rel, str) or not rel or rel.startswith('/') or '\\' in rel
            or has_control_chars(rel)):
        return None
    parts = rel.split('/')
    if any(part in ('', '.', '..') for part in parts):
        return None
    return parts


def has_parent_symlink(base, parts):
    cur = base
    for part in parts[:-1]:
        cur = cur / part
        if cur.is_symlink():
            return True
    return False
