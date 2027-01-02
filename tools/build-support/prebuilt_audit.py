# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Format and content gates shared by the release writer and the offline reader."""
from functools import cache
import hashlib
import json
from pathlib import Path
import re
import runpy
import struct
import tarfile
import tomllib
import uuid
import zlib

ROOT = Path(__file__).resolve().parents[2]
PINS = tomllib.loads((ROOT / 'pins/prebuilt-exclusions.lock.toml').read_text())['file']
UEFI = runpy.run_path(str(ROOT / 'tools/fw-extract-stock-uefi.py'))
NAMES = [Path(pin['path']).name.lower() for pin in PINS]
NAMES += ['bd_p81.elf', 'bd_p81gl.elf', 'regdb_xiaomi.bin', 'novatek_nt36532e_boe_fw.bin',
          'novatek_nt36532e_csot_fw.bin']
PRIVATE = NAMES + [
    'mipps_keys_local', 'mipps-keys.bin', 'mippskeys', 'piano-sensors.pack', 'identity.bin',
    'libclang_rt.cc_kext', 'kernelcollection', 'kernel_debug_kit', 'desktop_collection.bin',
    'iomobileframebufferabi.h', '.sdk/', '.sdk\\', '.sdk\x00', '.kdk', '.ipsw', 'kdk_', 'sdksettings.json',
    'kernelcache.release', 'llvm_profile_file', '___llvm_profile_register_function', 'lprofgethostname',
    'basesystem.dmg', 'os.dmg', '.aea', '.xip', 'dyld_shared_cache_arm64e', '.trustcache', '.fcs.pem', 'apple/26c62', 'private-key', 'begin private key',
    '/home/', '/users/', '/private/var/folders/', '/private/tmp/', '/run/private/', '/root/', '/tmp/',
]
MARKERS = tuple(m.encode(enc) for m in PRIVATE for enc in ('ascii', 'utf-16le'))
DIGESTS = tuple(m for entry in PINS for pin in (entry, *entry.get('variants', ()))
                for m in (pin['sha256'].encode(), bytes.fromhex(pin['sha256'])))
STOCK_GUID = uuid.UUID('A1E235DE-E825-4591-9623-C43175811826').bytes_le
# Only generated APRIORI, PcdDxe and the alignment section in the source-built piano profile.
RAW = {
    '9E21FD93-9C72-4C15-8C4B-E77F1DB2D792': hashlib.sha256(b'').hexdigest(),
    'FC510EE7-FFDC-11D4-BD41-0080C73C8881': 'f1ac0e8d1d20d5c260fd6a85364c96eb4459948cf59c935a2a347d1ce2d0b011',
    '80CF7257-87AB-47F9-A3FE-D50B76D89541': '95a2b3f1ca560f66f8a1bccc2a2add48c6a49694d9b1f124a95c3ab8d11ee47a',
}


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def link_map(data):
    check(b'# Object files:' in data and b'# Symbols:' in data, 'missing kernel link map')
    objects = data.split(b'# Object files:', 1)[1].split(b'# Sections:', 1)[0].lower()
    check(b'.o' in objects and not any(token in objects for token in
          (b'libclang_rt', b'.sdk/', b'.kdk/', b'/kdk/', b'mipps_keys_local', b'desktop_collection')),
          'non-public kernel link input')


# Shared outer signatures. RAM utilities and source code can themselves
# contain magic constants. The regular prebuilt roles additionally reject
# embedded archive headers and noncanonical padding.
CONTAINERS = (b'!<arch>\n', b'!<thin>\n', b'PK\x03\x04', b'PK\x05\x06', b'PK\x07\x08', b'ANDROID!',
              b'\x1f\x8b', b'BZh', b'\xfd7zXZ\x00', b'\x28\xb5\x2f\xfd', b'070701', b'070702',
              b'070707', b'pbzx', b'7z\xbc\xaf\x27\x1c', b'Rar!\x1a\x07', b'\x04\x22\x4d\x18')


def reject_container(name, data):
    # POSIX and GNU tar have no magic at byte zero. A V7 header has
    # only a checksum. TarInfo validates both types without extracting.
    if data[257:262] == b'ustar':
        raise ValueError(f'{name}: unexpected nested tar')
    if len(data) >= 512 and data[148:156].strip(b' \0').isdigit():
        try:
            tarfile.TarInfo.frombuf(data[:512], 'utf-8', 'surrogateescape')
        except tarfile.HeaderError:
            pass
        else:
            raise ValueError(f'{name}: unexpected nested tar')
    check(not data.startswith(CONTAINERS), f'{name}: unexpected container')


def stock_payload(name, data):
    # Reject a renamed file, a whole image inside another member or a recognizable
    # unaligned slice. Search keys and SHA-256 windows are public metadata only.
    for pin in PINS:
        for variant in (pin, *pin.get('variants', ())):
            if len(data) == variant['size']:
                check(hashlib.sha256(data).hexdigest() != variant['sha256'], f'{name}: stock payload')
        for _, prefix, digest in pin['windows']:
            key = prefix.to_bytes(2, 'big')
            pos = data.find(key)
            while pos != -1:
                check(hashlib.sha256(data[pos:pos + 64]).hexdigest() != digest, f'{name}: stock payload window')
                pos = data.find(key, pos + 1)
    # Variant bytes need not be present on the build host. Search embedded ELF
    # and A8xx microcode starts (reserved word and version), then compare the
    # complete image digest. Keep every existing unaligned 64-byte window.
    for start, suffix in ((rb'\x7fELF', ('.elf', '.mbn')), (rb'\x00{4}.\x00.\x01', ('.fw',))):
        candidates = [v for p in PINS if p.get('path', '').endswith(suffix)
                      for v in p.get('variants', ()) if v['size'] <= len(data)]
        if candidates:
            for match in re.finditer(start, data, re.S):
                pos = match.start()
                for variant in candidates:
                    if pos + variant['size'] <= len(data):
                        digest = hashlib.sha256(memoryview(data)[pos:pos + variant['size']]).hexdigest()
                        check(digest != variant['sha256'], f'{name}: embedded stock payload')


def reject_private_key(name, data):
    check(not re.search(rb'-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----\s+[A-Za-z0-9+/=]{24}', data),
          f'{name}: private key')


def scan(name, data):
    reject_private_key(name, data)
    check(Path(name).name.lower() not in NAMES, f'{name}: private firmware filename')
    lower = data.lower()
    check(not any(marker in lower for marker in MARKERS) and STOCK_GUID not in data,
          f'{name}: forbidden release marker')
    check(not any(d in data or (len(d) == 64 and d in lower) for d in DIGESTS), f'{name}: stock digest')
    check(not re.search(rb'(?i)(?:[a-z]:\\users\\|(?:macosx|iphoneos)[0-9.]*\.sdk|(?:^|[/\\])(?:trustcache|kdk|sdk|kc)(?:[ /_.-]|$))', data),
          f'{name}: private host or Apple input')
    check(not re.search(rb'(?i)"(?:keyed|mipps_keys)"\s*:\s*(?:true|[1-9])', data), f'{name}: keyed cache')
    for match in re.finditer(b'PMIPKEY1', data):
        start = match.end()
        check(data[start:start + 4] == bytes(4), f'{name}: populated MiPPS table')
    stock_payload(name, data)
    # Archive wrappers inside code or alignment gaps are equally unsupported.
    # Use complete magic values to avoid accidental two-byte opcode matches.
    check(not any(m in data for m in (b'!<arch>\n', b'!<thin>\n', b'PK\x03\x04', b'\xfd7zXZ\x00',
                                       b'\x28\xb5\x2f\xfd', b'ANDROID!')),
          f'{name}: embedded container')
    for match in re.finditer(rb'\x1f\x8b\x08[\x00-\x1f].{4}[\x00\x02\x04][\x00-\x0d\xff]', data, re.S):
        # xnu-12377.121.6 bsd/net/dlil.c includes sumdata[] in DEVELOPMENT
        # kernels for sum16 validation. Only the exact open source vector is valid.
        pos = match.start()
        vector = data[pos:pos + 325]
        check(name == 'builder/out/k27/kernel.macho'
              and hashlib.sha256(vector).hexdigest() == 'e96728a2a67fdf87f8d8aabc0796fb64ee231c2c2b8e43601ea46bae57b40830'
              and any(label == b'__const' and start <= pos and pos + len(vector) <= end
                      for label, start, end in macho(name, data)), f'{name}: unexpected gzip data')
        scan('XNU sum16 test vector', zlib.decompress(vector, wbits=31))
    reject_container(name, data)
    check(b'ustar\x0000' not in data, f'{name}: unexpected container')


def macho(name, data):
    check(len(data) >= 32 and data[:4] == b'\xcf\xfa\xed\xfe', f'{name}: expected Mach-O 64')
    cpu, _, kind, commands, total = struct.unpack_from('<5I', data, 4)
    check(cpu == 0x100000c and commands and 32 + total <= len(data), f'{name}: invalid arm64 commands')
    allowed = (1,) if name.endswith('.o') else (2,) if name.endswith('kernel.macho') else (2, 6, 8)
    check(kind in allowed, f'{name}: wrong Mach-O type')
    offset = 32
    sections = []
    for _ in range(commands):
        check(offset + 8 <= 32 + total, f'{name}: bad load command')
        cmd, size = struct.unpack_from('<II', data, offset)
        check(size >= 8 and size % 8 == 0 and offset + size <= 32 + total, f'{name}: bad command length')
        if cmd == 0x19:
            check(size >= 72, f'{name}: bad segment')
            count, = struct.unpack_from('<I', data, offset + 64)
            check(size == 72 + count * 80, f'{name}: bad section table')
            for i in range(count):
                sec = offset + 72 + i * 80
                label = data[sec:sec + 16].rstrip(b'\0')
                length, start = struct.unpack_from('<QI', data, sec + 40)
                flags, = struct.unpack_from('<I', data, sec + 64)
                if flags & 255 in (1, 12, 18) or not length:
                    continue
                check(start >= 32 + total and start + length <= len(data), f'{name}: section outside object')
                check(label not in (b'__firmware', b'__incbin', b'__keybag', b'__trustcache')
                      and not label.startswith(b'__llvm_prf_'), f'{name}: private section')
                sections.append((label, start, start + length))
        elif cmd == 2:
            check(size == 24, f'{name}: malformed symbol table')
            sym, count, strings, length = struct.unpack_from('<4I', data, offset + 8)
            check(sym + count * 16 <= len(data) and strings + length <= len(data), f'{name}: truncated symbols')
            table = data[strings:strings + length].lower()
            check(not re.search(rb'(?:mipps_?keys_local|mipps_?key_table|local_?mipps_?keys)', table),
                  f'{name}: keyed symbols')
        offset += size
    check(offset == 32 + total and (sections or kind == 1), f'{name}: incomplete Mach-O')
    return sections


def elf(name, data):
    check(len(data) >= 64 and data[:6] == b'\x7fELF\x02\x01', f'{name}: expected little-endian ELF64')
    kind, machine = struct.unpack_from('<HH', data, 16)
    check(machine == 62 and kind in ((1,) if name.endswith('.ko') else (2, 3)), f'{name}: wrong ELF type')
    ph, sh = struct.unpack_from('<QQ', data, 32)
    phsize, phnum, shsize, shnum = struct.unpack_from('<4H', data, 54)
    check(shsize == 64 and shnum and sh + shnum * 64 <= len(data), f'{name}: invalid ELF sections')
    check((not phnum or phsize == 56) and ph + phnum * phsize <= len(data), f'{name}: invalid ELF segments')
    for i in range(phnum):
        check(struct.unpack_from('<I', data, ph + i * phsize)[0] != 3, f'{name}: dynamically linked host tool')
    for i in range(shnum):
        sec = sh + 64 * i
        typ, flags = struct.unpack_from('<IQ', data, sec + 4)
        pos, size = struct.unpack_from('<QQ', data, sec + 24)
        check(not flags & 0x800 and (typ == 8 or pos + size <= len(data)), f'{name}: unsupported ELF section')


def firmware_volume(name, data):
    check(len(data) == 0x300000 and data[40:44] == b'_FVH', f'{name}: invalid piano FD')
    ctx = {'files': [], 'audit': lambda payload: scan(name, payload)}
    UEFI['parse_volume'](data, name, ctx)
    files = ctx['files']
    check([e['type'] for e in files] == ['SEC', 'FV_IMAGE', 'FREEFORM', 'DXE_CORE'] + ['DRIVER'] * 16,
          f'{name}: unexpected FFS files')
    expected = ('DxeCore PcdDxe RuntimeDxe ArmCpuDxe ArmGicDxe ArmTimerDxe MetronomeDxe ResetSystemRuntimeDxe '
                'DevicePathDxe SimpleFbDxe ConSplitterDxe PianoButtonsDxe EnglishDxe DiskIoDxe Fat UfsEspDxe UniXNULaunchDxe')
    check([UEFI['ui_name'](entry) for entry in files[3:]] == expected.split(), f'{name}: unexpected DXE list')
    seen = {}
    for entry in files:
        for kind, payload in entry['sections']:
            check(kind in (0x10, 0x12, 0x13, 0x15, 0x18, 0x19), f'{name}: unsupported FFS section')
            scan(name, payload)
            if kind == 0x19:
                guid = entry['guid']
                check(guid not in seen, f'{name}: duplicate RAW section')
                seen[guid] = hashlib.sha256(payload).hexdigest()
    check(seen == RAW, f'{name}: unapproved RAW section')


# These consumers use public board metadata as string literals and verification
# constants. Keep those literals local too. Only these exact sections of these
# files may refer to repository pins. No uploaded values, code offsets,
# arbitrary bytes, MiPPS fields or user-provided paths are accepted.
ABL = 'boot-inputs/piano-abl.dtb'
REFERENCES = {
    ABL: ('dtb', False),
    'graphics/TurnipMetal.bundle/Contents/MacOS/TurnipMetal': ('mesa', False),
    'graphics/TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib': ('mesa', False),
    'builder/out/k27/kernel.macho': ('xnu', False),
    'native-kexts/Sm8750Gpu/coalesced/VendorFirmware.o': ('Adreno830/', True),
    'native-kexts/Sm8750Wifi/Sm8750Wifi.o': ('WCN7860/', False),
    'native-kexts/Sm8750Wifi/WifiFirmware.o': ('WCN7860/', True),
    'native-kexts/Sm8750Video/Sm8750Video.o': ('Sm8750Video/', True),
    'native-kexts/Sm8750Sensors/Sm8750Sensors.o': ('sensors/', False),
    'wifi/install/usr/local/libexec/wcn7860-firmware': ('WCN7860/', False),
    'graphics/adreno-firmware': ('Adreno830/', False),
}


def literals(name):
    group, hashes = REFERENCES[name]
    if group == 'dtb':
        return [(b'fdt', Path(pin['path']).name.encode()) for pin in PINS if pin['path'] != 'SecParti.cfg']
    if group == 'mesa':
        # Mesa runtime log templates, not build directories.
        return [(b'__cstring', b'/tmp/mesa_%s_%d_XXXXXX.log\0'),
                (b'__cstring', b'/tmp/%s_%04d.%02d.%02d_%02d.%02d.%02d.rmv\0')]
    if group == 'xnu':
        # Open XNU runtime diagnostics, never an actual cache or a host path.
        return [(b'__cstring', text) for text in (b'/var/tmp/panic.trace\0', b'site.TrustCache_t\0',
                b'/private/var/root/testdata\0', b'Unexpected /chosen/memory-map/TrustCache property size ')]
    if group == 'sensors/':
        return [(b'__cstring', b'EFI/UniXNU/piano-sensors.pack\0'), (b'__cstring', b'sensors/piano-sensors.pack\0')]
    result = []
    for pin in PINS:
        if pin['path'].startswith(group):
            result.append((b'__cstring', Path(pin['path']).name.encode()))
            if hashes:
                result.append((b'__const', bytes.fromhex(pin['sha256'])))
    # Literal indices are serialized. Append new fields to retain the original indices.
    if hashes:
        result.extend((b'__const', bytes.fromhex(v['sha256'])) for p in PINS
                      if p['path'].startswith(group) for v in p.get('variants', ()))
    return result


def _fields(name, data):
    if name == ABL:
        # The verifier also requires the complete restored blob to match the
        # pinned Linux release hash. Only properties in the structure block vary.
        check(len(data) >= 40 and data[:4] == b'\xd0\x0d\xfe\xed', 'malformed ABL device tree')
        start, = struct.unpack_from('>I', data, 8)
        size, = struct.unpack_from('>I', data, 36)
        check(40 <= start < start + size <= len(data), 'invalid ABL structure bounds')
        return [(b'fdt', start, start + size)]
    return macho(name, data)


def separate(name, data):
    """Split only known public constant fields. The assembled digest binds the original signed file."""
    if name not in REFERENCES:
        return data, []
    layout = _fields(name, data)
    fields = []
    template = bytearray(data)
    for index, (kind, literal) in enumerate(literals(name)):
        for section, (label, start, end) in enumerate(layout):
            if label != kind:
                continue
            pos = start
            while (pos := data.find(literal, pos, end)) >= 0:
                fields.append([section, pos - start, index])
                template[pos:pos + len(literal)] = bytes(len(literal))
                pos += len(literal)
    check(len(fields) <= 48, f'{name}: unexpected literal count')
    return bytes(template), fields


def assemble(name, data, fields):
    check(isinstance(fields, list) and len(fields) <= 48, f'{name}: invalid local metadata')
    if not fields:
        return data
    check(name in REFERENCES, f'{name}: unexpected local references')
    layout = _fields(name, data)
    values = literals(name)
    result = bytearray(data)
    for entry in fields:
        check(isinstance(entry, list) and len(entry) == 3 and all(type(i) is int and i >= 0 for i in entry),
              f'{name}: malformed local reference')
        section, relative, index = entry
        check(section < len(layout) and index < len(values), f'{name}: unknown local reference')
        label, start, end = layout[section]
        kind, literal = values[index]
        pos = start + relative
        check(label == kind and pos + len(literal) <= end and result[pos:pos + len(literal)] == bytes(len(literal)),
              f'{name}: unexpected literal destination')
        result[pos:pos + len(literal)] = literal
    restored = bytes(result)
    check(separate(name, restored) == (data, fields), f'{name}: inconsistent literal map')
    return restored


def validate(name, data, mode):
    check(data and len(data) < 512 << 20, f'{name}: empty or oversized product')
    scan(name, data)
    if name.endswith('.fd'):
        firmware_volume(name, data)
    elif name.endswith('.efi'):
        check(data[:2] == b'MZ' and len(data) >= 64, f'{name}: missing PE header')
        pos, = struct.unpack_from('<I', data, 60)
        check(pos + 24 <= len(data) and data[pos:pos + 6] == b'PE\0\0\x64\xaa', f'{name}: expected AArch64 PE')
        sections, = struct.unpack_from('<H', data, pos + 6)
        optional, = struct.unpack_from('<H', data, pos + 20)
        start = pos + 24 + optional
        check(sections and start + sections * 40 <= len(data), f'{name}: invalid PE section bounds')
        for i in range(sections):
            size, off = struct.unpack_from('<II', data, start + i * 40 + 16)
            check(off + size <= len(data), f'{name}: truncated PE')
    elif name.endswith('.dtb'):
        check(data[:4] == b'\xd0\x0d\xfe\xed' and int.from_bytes(data[4:8], 'big') == len(data),
              f'{name}: unexpected device tree')
    elif name in ('mkapfs', 'apfsck', 'macho-inventory') or name.endswith('.ko'):
        elf(name, data)
    elif name.endswith(('.o', '.macho', '.dylib')) or (mode == 0o755 and not name.endswith('sm8750-airportd-kick')):
        macho(name, data)
    elif name.endswith('sm8750-airportd-kick'):
        check(data.startswith(b'#!'), f'{name}: expected launch script')


@cache
def _owner_digests():
    profile = tomllib.loads((ROOT / 'pins/stock-piano.toml').read_text())
    rows = [*profile['sensors']['files'], *profile['firmware']]
    rows.extend(r['global_variant'] for r in profile['firmware'] if 'global_variant' in r)
    rows.extend(v for r in profile['firmware'] for v in r.get('variants', ()))
    return {r['sha256'] for r in rows} | {v['sha256'] for p in PINS for v in (p, *p.get('variants', ()))}


def _ram_json(name, data):
    """The four generated metadata files, the source USB ABI and two-field license records only."""
    if name in ('etc/piano-installer.json', 'etc/stock-board.json', 'opt/installer/release-identity.json',
                'opt/installer/release.json'):
        check(isinstance(json.loads(data), dict), f'{name}: invalid installer metadata')
        return
    prefix = 'opt/installer/src/'
    check(name.startswith(prefix + 'drivers/'), f'{name}: unexpected installer JSON')
    source = ROOT / name[len(prefix):]
    check(source.is_file() and not source.is_symlink(), f'{name}: unknown source metadata')
    if name == prefix + 'drivers/soc/usb/host/data/usb-xhci/abi-26C62-mac17j.json':
        check(data == source.read_bytes(), 'unexpected USB ABI data')
        return
    entry = json.loads(source.read_text())
    license_fields = {key: entry[key] for key in ('bundle', 'copyright') if isinstance(entry.get(key), str)}
    check(len(license_fields) == 2 and data == json.dumps(license_fields).encode(), f'{name}: non-license driver data')


BUNDLE = 'opt/installer/prebuilt/'
PIN = 'opt/installer/prebuilt.sha256'
IDENTITY = 'opt/installer/release-identity.json'


def _ram_bundle(members):
    files = {name[len(BUNDLE):]: data for name, data in members.items() if name.startswith(BUNDLE)}
    if files or BUNDLE[:-1] in members:
        check(BUNDLE[:-1] in members and PIN in members and IDENTITY in members, 'missing release pin or identity')
        module = runpy.run_path(str(ROOT / 'tools/build-support/prebuilt.py'))
        module['verify_files'](files, sums_sha256=hashlib.sha256(members[PIN]).hexdigest(),
                               expected_identity=json.loads(members[IDENTITY]))


def _ram_member(name, mode, data):
    """Public pins may name a private input. Payloads are never allowed."""
    import stat
    path = Path(name)
    check(not path.is_absolute() and '..' not in path.parts and path.as_posix() == name and name != '.',
          'noncanonical RAM path')
    check(stat.S_ISLNK(mode) or stat.S_ISDIR(mode) or stat.S_ISREG(mode), 'unexpected RAM object')
    if name == BUNDLE[:-1]:
        check(mode == (stat.S_IFDIR | 0o555), 'expected read-only prebuilt directory')
    if name.startswith(BUNDLE):
        # Both inventory passes audit these bytes together, including every decoded archive member.
        check(mode == (stat.S_IFREG | 0o444), 'expected read-only release file')
        return [mode, len(data), hashlib.sha256(data).hexdigest()]
    lower = name.lower()
    check(not lower.startswith(('lib/firmware/', 'usr/lib/firmware/', 'run/owner/'))
          and path.name.lower() not in NAMES and 'mipps_keys' not in lower
          and not lower.endswith(('.ipsw', '.aea', '.dmg', '.fw', '.mbn', '.bin', '.ini', '.pack', '.trustcache'))
          and not re.search(r'(?:^|/)(?:vendor|odm|persist)/.*\.json$', lower), f'{name}: private installer member')
    if stat.S_ISLNK(mode):
        depth = 0
        target = Path(data.decode())
        for part in (target if target.is_absolute() else path.parent / target).parts:
            depth += -1 if part == '..' else 1
            check(depth >= 0, 'escaping RAM symlink')
    if stat.S_ISDIR(mode):
        check(not data, 'nonempty directory record')
    digest = hashlib.sha256(data).hexdigest()
    if stat.S_ISREG(mode):
        check(digest not in _owner_digests(), f'{name}: owner firmware or sensor payload')
        stock_payload(name, data)
        if lower.endswith('.json'):
            _ram_json(name, data)
        check(not re.search(rb'(?m)^[ \t]*(?:default_mapping_[xy]|project_vendor_id|cfg_lcd_base_edge)\s*=',
                            data), f'{name}: THP calibration')
        reject_container(name, data)
        check(not data.startswith((b'AEA1', b'SSCPACK1', b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe')),
              f'{name}: Apple input or owner pack')
        reject_private_key(name, data)
        for match in re.finditer(b'PMIPKEY1', data):
            rest = data[match.end():match.end() + 4]
            check(rest == bytes(4) or (rest[:1] in (b"'", b'"') and b'\0' not in data),
                  f'{name}: populated MiPPS table')
    return [mode, len(data), digest]


def ram_inventory(root):
    """Record the complete, trusted staging tree outside the image, before packing."""
    import os
    result, members = {}, {}
    for path in sorted(root.rglob('*')):
        name = path.relative_to(root).as_posix()
        data = os.readlink(path).encode() if path.is_symlink() else path.read_bytes() if path.is_file() else b''
        result[name] = _ram_member(name, path.lstat().st_mode, data)
        if name.startswith(BUNDLE) or name in (BUNDLE[:-1], PIN, IDENTITY):
            members[name] = data
    _ram_bundle(members)
    return result


def audit_newc(raw, inventory):
    """Require exactly one canonical newc and match every byte, type and link against the independent staging tree."""
    pos, seen, members = 0, set(), {}
    while True:
        header = raw[pos:pos + 110]
        check(len(header) == 110 and header.startswith(b'070701'), 'bad newc header')
        ino, mode, uid, gid, nlink, mtime, size, major, minor, rmajor, rminor, length, crc = struct.unpack(
            '>13I', bytes.fromhex(header[6:].decode()))
        check(not any((uid, gid, mtime, major, minor, rmajor, rminor, crc)) and nlink == 1 and 1 < length < 1024,
              'bad newc metadata')
        pos += 110
        name = raw[pos:pos + length - 1].decode()
        start = (pos + length + 3) & ~3
        end = start + size
        check('\0' not in name and not any(raw[pos + length - 1:start]) and end <= len(raw), 'bad newc length')
        pos = (end + 3) & ~3
        check(not any(raw[end:pos]), 'hidden newc padding')
        if name == 'TRAILER!!!':
            check(pos == len(raw) and not (ino or mode or size), 'extra newc data')
            break
        check(name not in seen and ino == len(seen) + 1, 'duplicate newc name')
        seen.add(name)
        check(_ram_member(name, mode, raw[start:end]) == inventory.get(name), f'{name}: unexpected installer member')
        if name.startswith(BUNDLE) or name in (BUNDLE[:-1], PIN, IDENTITY):
            members[name] = raw[start:end]
    check(seen == inventory.keys(), 'missing newc member')
    _ram_bundle(members)
    # Search even unaligned, renamed stock slices. Public two-byte filters
    # and hashes are metadata and contain none of the reference payload.
    for pin in PINS:
        for _, prefix, digest in pin['windows']:
            key = prefix.to_bytes(2, 'big')
            pos = raw.find(key)
            while pos != -1:
                check(hashlib.sha256(raw[pos:pos + 64]).hexdigest() != digest, 'stock payload window')
                pos = raw.find(key, pos + 1)
    return len(seen)


def audit_installer(path, inventory, *, export=None):
    """Verify AVB padding/footer, Android v2, exactly one pinned Linux Image, DTB, XZ/CRC32 and the entire newc."""
    import lzma
    import tempfile
    hook = runpy.run_path(str(ROOT / 'tools/boot-hook.py'))
    pin = tomllib.loads((ROOT / 'pins/kernel-build.lock.toml').read_text())['linux_boot_piano']
    capacity = hook['load_board_config'](ROOT / 'boards/piano/board.toml')['boot_bytes']
    check(path.stat().st_size == capacity, 'unexpected installer capacity')
    data = path.read_bytes()
    info = hook['read_v2_boot'](data)
    check(info and info['compressed'] and not info['second'], 'bad v2 layout')
    raw = data[4096:4096 + struct.unpack_from('<I', data, 8)[0]]
    dec = zlib.decompressobj(wbits=31)
    kernel = dec.decompress(raw, 64 << 20)
    check(dec.eof and not dec.unused_data and hashlib.sha256(kernel).hexdigest() == pin['image_sha256']
          and hashlib.sha256(info['dtb']).hexdigest() == pin['dtb_sha256'], 'wrong Linux or DTB')
    xz = info['ramdisk']
    cmd = info['cmdline']
    check(cmd.endswith(b'piano.initrd_sha256=' + hashlib.sha256(xz).hexdigest().encode()), 'wrong ramdisk hash')
    payload = hook['write_v2_boot'](raw, xz, info['dtb'], cmd, info['version'], info['addresses'])
    with tempfile.TemporaryDirectory() as work:
        expected = Path(work) / 'installer.img'
        hook['seal_boot_image'](payload, capacity, None, ROOT / 'tools/build-support/avbtool.py', expected)
        check(hashlib.sha256(expected.read_bytes()).digest() == hashlib.sha256(data).digest(), 'unexpected AVB or padding')
    decoder = lzma.LZMADecompressor(format=lzma.FORMAT_XZ, memlimit=128 << 20)
    cpio = decoder.decompress(xz, max_length=256 << 20)
    check(decoder.eof and not decoder.unused_data and decoder.check == lzma.CHECK_CRC32, 'bad initramfs stream')
    count = audit_newc(cpio, inventory)
    if export:
        export(data, payload, len(raw), {'Image': kernel, 'initramfs.img': xz,
                                         'piano.dtb': info['dtb'], 'cmdline': cmd + b'\n'})
    return count
