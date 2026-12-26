# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Shared PMK8550 SDAM2 and CVP/ramoops hardware-contract validators."""
from pathlib import Path
import re

SDAM_MIN_OFFSET = 0x45
SDAM_MAX_OFFSET = 0x7F
SDAM_STOCK_DT_CELLS = frozenset({0x48, 0x58, *range(0x76, 0x7C), 0x9A, 0x9C, 0x9F, 0xA2})
# Firmware-owned cells: 0x49 bootflag, 0x4a bootguard, 0x70 boot site, plus reserved/stock DT cells.
# Stock piano firmware clears 0x7d..0x7f to 0x00 across Fastboot reboots.
SDAM_RESERVED = SDAM_STOCK_DT_CELLS | frozenset({
    0x49, 0x4A, 0x4E, *range(0x5A, 0x62), 0x67, 0x70, 0x7C, 0x7D, 0x7E, 0x7F,
})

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


def _strip_dts_comments(text):
    """Strip /* ... */ and // ... comments from DTS text while preserving string literals and newlines."""
    out = []
    i = 0
    n = len(text)
    in_str = False
    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if ch == '\\' and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
        elif ch == '/' and i + 1 < n and text[i + 1] == '/':
            i += 2
            while i < n and text[i] != '\n':
                i += 1
        elif ch == '/' and i + 1 < n and text[i + 1] == '*':
            i += 2
            while i + 1 < n and not (text[i] == '*' and text[i + 1] == '/'):
                if text[i] == '\n':
                    out.append('\n')
                i += 1
            i += 2 if i + 1 < n else 1
            out.append(' ')
        else:
            out.append(ch)
            i += 1
    return ''.join(out)


def _scan_braced_block(text, open_brace):
    """Given the index of '{', return the index of the matching '}' or raise ValueError."""
    depth = 0
    in_str = False
    i = open_brace
    n = len(text)
    while i < n:
        ch = text[i]
        if in_str:
            if ch == '\\' and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch == '{':
                depth += 1
            elif ch == '}':
                depth -= 1
                if depth == 0:
                    return i
        i += 1
    raise ValueError('Unbalanced braces in DTS')


def _direct_child_nodes(body):
    """Yield (header_text, child_body) for direct child nodes inside a DTS node body."""
    i = 0
    n = len(body)
    stmt_start = 0
    in_str = False
    while i < n:
        ch = body[i]
        if in_str:
            if ch == '\\' and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
        elif ch == '"':
            in_str = True
        elif ch == ';':
            stmt_start = i + 1
        elif ch == '{':
            end = _scan_braced_block(body, i)
            yield body[stmt_start:i].strip(), body[i + 1:end]
            i = end
            stmt_start = i + 1
        i += 1


def _strip_child_blocks(body):
    """Return a DTS node body containing only its direct properties (nested {...} blocks removed)."""
    out = []
    i = 0
    n = len(body)
    in_str = False
    while i < n:
        ch = body[i]
        if in_str:
            out.append(ch)
            if ch == '\\' and i + 1 < n:
                out.append(body[i + 1])
                i += 2
                continue
            if ch == '"':
                in_str = False
        elif ch == '"':
            in_str = True
            out.append(ch)
        elif ch == '{':
            i = _scan_braced_block(body, i)
            out.append(' ')
        else:
            out.append(ch)
        i += 1
    return ''.join(out)


def parse_dts_cvp(dts_text):
    """Extract (base, size) of the sole cvp@<hex> child node inside reserved-memory."""
    stripped = _strip_dts_comments(dts_text)
    reserved_blocks = []
    for header, body in _direct_child_nodes(stripped):
        # Handle root "/" wrapper node containing reserved-memory (even after /include/ directives).
        if re.search(r'(?:^|\s)/$', header):
            for sub_hdr, sub_body in _direct_child_nodes(body):
                if re.search(r'(?:^|[:\s])reserved-memory$', sub_hdr):
                    reserved_blocks.append(sub_body)
        elif re.search(r'(?:^|[:\s])reserved-memory$', header):
            reserved_blocks.append(body)
    cvp_nodes = []
    for rbody in reserved_blocks:
        for header, body in _direct_child_nodes(rbody):
            m = re.search(r'(?:^|[:\s])cvp@([0-9a-fA-F]+)$', header)
            if m:
                cvp_nodes.append((m.group(1), body))
    if not cvp_nodes:
        raise ValueError('DTS is missing cvp@<hex> reserved-memory node with 2-cell reg')
    if len(cvp_nodes) > 1:
        raise ValueError(f'DTS has multiple cvp@<hex> reserved-memory nodes ({len(cvp_nodes)})')
    addr_hex, body = cvp_nodes[0]
    direct_props = _strip_child_blocks(body)
    match = re.search(
        r'\breg\s*=\s*<\s*0x[0-9a-fA-F]+\s+(0x[0-9a-fA-F]+)\s+0x[0-9a-fA-F]+\s+(0x[0-9a-fA-F]+)\s*>',
        direct_props,
    )
    if match is None:
        raise ValueError('DTS is missing cvp@<hex> reserved-memory node with 2-cell reg')
    node_addr = int(addr_hex, 16)
    base = int(match.group(1), 16)
    size = int(match.group(2), 16)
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
