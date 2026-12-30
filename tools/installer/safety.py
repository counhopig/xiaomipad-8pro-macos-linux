# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host diagnostics. Never forward raw Fastboot output to a shareable report."""
import json
import re
import subprocess
import sys

from transport import FASTBOOT_TIMEOUT

NEXT = 'tools/install preflight'
RULES = (
    'DO NOT run fastboot flash boot_a/boot_b or force a slot switch (fastboot --set-active=...)',
    'DO NOT erase userdata/super/metadata',
    'DO NOT fastboot flashing lock',
    'DO NOT delete unknown GPT partitions',
)
HINTS = (
    ('Unfinished LP snapshot', '等待系统更新合并完成 / Wait for Android OTA merge.', RULES[1]),
    ('Only active slot A', '需要 A 槽 / Slot A required.', 'DO NOT force a slot change'),
    ('Active slot changed', '槽位已变 / Active slot changed.', 'DO NOT force a slot change'),
    ('Not running the RAM installer', '未验证安装环境 / RAM installer unverified.', RULES[0]),
    ('lacks host-only startup support', '缺少主机模式 / Host-only gate missing.', RULES[0]),
    ('Protected partition', '分区表不匹配 / GPT mismatch.', RULES[3]),
)
FIELDS = ('current-slot', 'slot-successful:a', 'slot-successful:b', 'slot-unbootable:a',
          'slot-unbootable:b', 'unlocked', 'product')


def explain(error):
    for pattern, hint, warning in HINTS:
        if pattern in str(error):
            print(f'停止 / Stop. {hint}\n{warning}\n只读检查 / Read-only check: {NEXT}', file=sys.stderr)
            break


def query(*args):
    try:
        result = subprocess.run(['fastboot', *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=FASTBOOT_TIMEOUT, check=False)
    except (OSError, subprocess.TimeoutExpired):
        return None
    if not result.returncode:
        return result.stdout.decode(errors='replace')
    return None


def variable(serial, field):
    output = query('-s', serial, 'getvar', field) or ''
    lines = re.findall(r'^(?:\(bootloader\) )?' + re.escape(field) + r':[ \t]*(\S+)[ \t\r]*$', output, re.M)
    if len(lines) != 1:
        return None
    value = lines[0].lower()
    if field == 'product':
        return 'piano' if value == 'piano' else 'other'
    allowed = ('a', 'b') if field == 'current-slot' else ('yes', 'no', 'true', 'false')
    return value if value in allowed else None


def report(args):
    version = query('--version')
    match = re.search(r'^fastboot version ([0-9]+(?:\.[0-9]+){1,3})\b', version or '', re.M)
    card = dict(python='.'.join(map(str, sys.version_info[:3])), fastboot=match[1] if match else None,
                state='fastboot_unavailable', serial='[redacted]', getvar=dict.fromkeys(FIELDS),
                safe_next_command=NEXT, guardrails=RULES)
    if version is None:
        return card
    listing = query('devices')
    if listing is None:
        card['state'] = 'discovery_failed'
        return card
    devices = [line.split()[0] for line in listing.splitlines()
               if len(line.split()) == 2 and line.split()[1] == 'fastboot']
    if args.serial:
        devices = [s for s in devices if s == args.serial]
    if len(devices) != 1:
        card['state'] = 'multiple_devices' if devices else 'device_not_found'
        return card
    serial = devices[0]
    if not re.fullmatch('[A-Za-z0-9_][A-Za-z0-9_-]*', serial):
        card['state'] = 'invalid_serial'
        return card
    if args.show_serial:
        card['serial'] = serial
    values = card['getvar'] = {field: variable(serial, field) for field in FIELDS}
    if values['product'] == 'other':
        card['state'] = 'wrong_device'
    elif values['current-slot'] == 'b':
        card['state'] = 'slot_b'
    elif values['unlocked'] in ('no', 'false'):
        card['state'] = 'locked'
    elif None in values.values():
        card['state'] = 'incomplete'
    elif values['slot-successful:a'] in ('no', 'false') or values['slot-unbootable:a'] in ('yes', 'true'):
        card['state'] = 'slot_a_unhealthy'
    else:
        card['state'] = 'inspected'
    return card


def preflight(args):
    card = report(args)
    if args.json:
        print(json.dumps(card, indent=2))
        return
    print('只读诊断，不能据此刷机 / Read-only diagnostics. No write authorization.')
    for key, value in card.items():
        if key != 'guardrails':
            print(f'{key}: {json.dumps(value) if isinstance(value, dict) else value}')
    print(*RULES, sep='\n')
