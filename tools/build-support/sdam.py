# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Shared PMK8550 SDAM2 and CVP/ramoops hardware-contract validators."""
from pathlib import Path
import re

SDAM_MIN_OFFSET = 0x45
SDAM_MAX_OFFSET = 0x7F
SDAM_STOCK_DT_CELLS = frozenset({0x48, 0x58, *range(0x76, 0x7C), 0x9A, 0x9C, 0x9F, 0xA2})
# Firmware-owned cells: 0x49 bootflag, 0x4a bootguard, 0x70 boot site, plus reserved/stock DT cells.
SDAM_RESERVED = SDAM_STOCK_DT_CELLS | frozenset({0x49, 0x4A, 0x4E, *range(0x5A, 0x62), 0x67, 0x70, 0x7C})

STAGE0_MAILBOX_SIZE = 0x1000
PANIC_RECORD_MAX_SIZE = 0x1FF00


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def collect_sdam_allocations(board):
    """Collect (name, offset, length, allow_reserved) tuples for all SDAM2 allocations declared in board.toml."""
    boot = board.get('boot', {})
    stage0 = boot.get('stage0', {})
    allocs = []
    if 'sdam_stage_offset' in stage0:
        allocs.append(('boot stage (sdam_stage_offset)', stage0['sdam_stage_offset'], 2, False))
    if 'sdam_trial_offset' in stage0:
        allocs.append(('trial ack (sdam_trial_offset)', stage0['sdam_trial_offset'], 2, False))
    if 'sdam_offset' in stage0:
        allocs.append(('boot mailbox (sdam_offset)', stage0['sdam_offset'], 8, False))
    trace = board.get('usb', {}).get('host', {}).get('trace_sdam_offset')
    if trace is not None:
        allocs.append(('USB host trace (trace_sdam_offset)', trace, 4, False))
    poll_off = board.get('sleep', {}).get('sdam_poll_offset')
    if poll_off is not None:
        allocs.append(('sleep forensics (sdam_poll_offset)', poll_off, 8, False))
    rtc_off = board.get('rtc', {}).get('sdam_offset')
    if rtc_off is not None:
        allocs.append(('RTC offset (rtc.sdam_offset)', rtc_off, 4, False))
    reboot_off = boot.get('menu', {}).get('reboot_reason_offset')
    if reboot_off is not None:
        # Stock DT reboot-reason@48 is shared via bits 1..7.
        allocs.append(('reboot_reason (reboot_reason_offset)', reboot_off, 1, True))
    return allocs


def validate_sdam_allocations(board, *, source='board.toml'):
    """Validate bounds, reserved-byte exclusion, and pairwise non-overlap for all SDAM2 allocations."""
    allocs = collect_sdam_allocations(board)
    for name, offset, length, allow_reserved in allocs:
        if not _is_int(offset) or not (SDAM_MIN_OFFSET <= offset <= SDAM_MAX_OFFSET - (length - 1)):
            raise ValueError(
                f'{source}: {name} {offset!r} must place {length} byte(s) inside '
                f'{SDAM_MIN_OFFSET:#x}..{SDAM_MAX_OFFSET:#x}'
            )
        if not allow_reserved:
            hit = sorted(b for b in range(offset, offset + length) if b in SDAM_RESERVED)
            if hit:
                hit_str = ', '.join(f'{b:#x}' for b in hit)
                raise ValueError(
                    f'{source}: {name} {offset:#x}..{offset + length - 1:#x} overlaps reserved SDAM byte(s): {hit_str}'
                )
    for i, (name_a, off_a, len_a, _) in enumerate(allocs):
        end_a = off_a + len_a
        for name_b, off_b, len_b, _ in allocs[i + 1:]:
            end_b = off_b + len_b
            if off_a < end_b and off_b < end_a:
                raise ValueError(
                    f'{source}: {name_a} {off_a:#x}..{end_a - 1:#x} overlaps '
                    f'{name_b} {off_b:#x}..{end_b - 1:#x}'
                )
    return allocs


def parse_dts_cvp(dts_text):
    """Extract (base, size) of the cvp@<hex> reserved-memory node from a board DTS."""
    match = re.search(
        r'\bcvp@([0-9a-fA-F]+)\s*\{[^}]*?\breg\s*=\s*<\s*0x[0-9a-fA-F]+\s+(0x[0-9a-fA-F]+)\s+0x[0-9a-fA-F]+\s+(0x[0-9a-fA-F]+)\s*>',
        dts_text,
        re.S,
    )
    if match is None:
        raise ValueError('DTS is missing cvp@<hex> reserved-memory node with 2-cell reg')
    node_addr = int(match.group(1), 16)
    base = int(match.group(2), 16)
    size = int(match.group(3), 16)
    if node_addr != base:
        raise ValueError(f'DTS cvp@{node_addr:x} unit address disagrees with reg base {base:#x}')
    return base, size


def validate_cvp_layout(board, firmware_board_pin, dts_text, *, source='board.toml'):
    """Cross-validate CVP/ramoops base, size, containment, and non-overlap across board, firmware pin, and DTS."""
    ramoops_base = firmware_board_pin['ramoops_base']
    console_off = firmware_board_pin['console_offset']
    console_size = firmware_board_pin['console_size']
    mailbox_base = board['boot']['stage0']['mailbox_base']
    panic_off = board['reset']['panic_record_offset']
    cvp_entries = [e for e in board.get('sensors', {}).get('reserved', []) if len(e) == 3 and e[0] == 'cvp']
    if len(cvp_entries) != 1:
        raise ValueError(f'{source}: expected exactly one sensors.reserved "cvp" entry')
    _, cvp_base, cvp_size = cvp_entries[0]
    dts_base, dts_size = parse_dts_cvp(dts_text)

    if not (ramoops_base == mailbox_base == cvp_base == dts_base):
        raise ValueError(
            f'{source}: CVP/ramoops base mismatch: firmware={ramoops_base:#x}, '
            f'mailbox={mailbox_base:#x}, sensors.reserved={cvp_base:#x}, dts={dts_base:#x}'
        )
    if cvp_size != dts_size:
        raise ValueError(f'{source}: CVP size mismatch: sensors.reserved={cvp_size:#x}, dts={dts_size:#x}')

    regions = [
        ('stage0 mailbox', 0, STAGE0_MAILBOX_SIZE),
        ('panic record', panic_off, PANIC_RECORD_MAX_SIZE),
        ('pstore-console', console_off, console_size),
    ]
    for name, off, size in regions:
        if not _is_int(off) or not _is_int(size) or off < 0 or size <= 0 or off + size > cvp_size:
            raise ValueError(
                f'{source}: {name} [{off!r}, +{size!r}) lies outside CVP window [0, {cvp_size:#x})'
            )
    for i, (name_a, off_a, size_a) in enumerate(regions):
        end_a = off_a + size_a
        for name_b, off_b, size_b in regions[i + 1:]:
            end_b = off_b + size_b
            if off_a < end_b and off_b < end_a:
                raise ValueError(
                    f'{source}: {name_a} [{off_a:#x}, {end_a:#x}) overlaps '
                    f'{name_b} [{off_b:#x}, {end_b:#x})'
                )
    return cvp_base, cvp_size
