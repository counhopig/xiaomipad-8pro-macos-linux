# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Experimental offline native arm64 assembly of a private piano android-macos bundle.

Assumes /project is a trusted release checkout in a caller-isolated sanitized process,
/port and /input are stable read-only inputs (an authenticated preassembled disk or pinned
raw Apple inputs), and /work is private writable scratch.
"""
import hashlib, importlib, json, lzma, re, runpy, stat, tomllib
import os, platform, shutil, subprocess, sys, tempfile
from pathlib import Path

PROJECT, PORT, INPUT, WORK, BUILD_LINK = Path('/project'), Path('/port'), Path('/input'), Path('/work'), Path('/build')
LAYOUT, APPLE_BUILD, MIB = 'android-macos', '26C62', 1 << 20
XZ_MEMLIMIT, XZ_MAX_BYTES = 128 * MIB, 256 * MIB  # Match tools/installer/main.py verify_installer.
SHA256_RE = re.compile(r'[0-9a-f]{64}')
UUID_RE = re.compile(r'[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}')
APPLE_PLAIN = frozenset(('OS', 'Cryptex1,SystemOS'))
APPLE_COMPONENTS = frozenset((*APPLE_PLAIN, 'Cryptex1,AppOS', 'StaticTrustCache',
                              'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache', 'KernelCache'))
PORT_PARITY_FILES = ('image/seed_settings.py', 'image/disabled-jobs', 'image/data-template.sh', 'image/system-cryptex.sh')
ROLE_NAMES = {
    'payload': 'BOOT.BIN', 'installer': 'installer.img', 'stage0': 'stage0.bin', 'uefi_esp': 'uefi-esp.img',
    'uni_xnu_efi': 'UniXNU.efi', 'unixnu_toml': 'unixnu.toml', 'disk': 'disk.sparse', 'disk_header': 'disk-header.sparse',
    'version': 'VERSION', 'esp': 'esp.fat', 'esp_firmware': 'esp-firmware.json',
}


def _need(ok, message):
    if not ok:
        raise ValueError(message)


def _sha256_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _load(rel):
    return runpy.run_path(str(PROJECT / rel))


def _load_port_modules():
    port_image = (PORT / 'image').resolve()
    if sys.path[:1] != [str(port_image)]:
        sys.path.insert(0, str(port_image))
    mods = {name: importlib.import_module(name) for name in ('apfs_vm', 'trust_gate', 'system_disk', 'build_volumes')}
    for name, mod in mods.items():
        _need(Path(getattr(mod, '__file__', '')).resolve().is_relative_to(port_image), f'{name} not from {port_image}')
    return tuple(mods.values())


def _cpio_extract(archive, member):
    out = subprocess.run(['cpio', '-i', '--to-stdout', '--quiet', member],
                         input=archive, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True).stdout
    _need(bool(out), f'missing initramfs member: {member}')
    return out


def _check_contract(sums_sha256, manifest_sha256, disk_sha256, disk_sectors, android_gib, *, require_disk_sha256=True):
    _need(sys.platform == 'linux' and platform.machine() == 'aarch64', 'native Linux arm64 required')
    digests = [('sums_sha256', sums_sha256), ('manifest_sha256', manifest_sha256)]
    if require_disk_sha256:
        digests.append(('disk_sha256', disk_sha256))
    for label, val in digests:
        _need(isinstance(val, str) and bool(SHA256_RE.fullmatch(val)), f'invalid {label}')
    for label, val in (('disk_sectors', disk_sectors), ('android_gib', android_gib)):
        _need(type(val) is int and val > 0, f'invalid {label}')
    _need(not os.environ.get('PROJECT_REVISION') and os.environ.get('BOARD', 'piano') == 'piano', 'invalid PROJECT_REVISION/BOARD')
    os.environ.update(BOARD='piano', PYTHONDONTWRITEBYTECODE='1')
    _need(all(r.is_dir() and not r.is_symlink() for r in (PROJECT, PORT, INPUT, WORK)), 'invalid mount dirs')
    _need(not any(WORK.iterdir()), '/work must be empty')
    _need(BUILD_LINK.is_symlink() and os.readlink(BUILD_LINK) == str(WORK / 'build'), '/build must symlink to /work/build')
    _need(not subprocess.check_output(['git', '-C', str(PROJECT), 'status', '--porcelain'], text=True).strip(), '/project must be a clean Git release checkout')


def _verify_installer(identity, prebuilt, manifest_sha256, stage, sums_bytes):
    self_img = _load('boot/installer/installer-self-image')
    raw = self_img['source'](INPUT / 'installer-manifest.json', self_img['MAX_METADATA'])
    (_, files), doc = self_img['manifest'](raw, manifest_sha256), prebuilt['_parse'](raw)
    _need(doc.get('version') == identity['version']
          and (doc['commit'] == identity['commit'] if 'commit' in doc else 'revision' not in doc), 'installer manifest mismatch')
    image = self_img['source'](INPUT / 'installer.img', files['installer.img']['size'])
    dec = lzma.LZMADecompressor(format=lzma.FORMAT_XZ, memlimit=XZ_MEMLIMIT)
    archive = dec.decompress(self_img['segments'](image, files)['initramfs.img'], max_length=XZ_MAX_BYTES)
    _need(dec.eof and not dec.unused_data, 'truncated, oversized or trailing initramfs xz stream')
    _need(prebuilt['_json'](prebuilt['_parse'](_cpio_extract(archive, 'opt/installer/release-identity.json'))) == prebuilt['_json'](identity), 'installer identity mismatch')
    _need(_cpio_extract(archive, 'opt/installer/prebuilt.sha256') == sums_bytes, 'installer prebuilt.sha256 mismatch')
    scanner_bytes = _cpio_extract(archive, 'opt/installer/bin/macho-inventory')
    scanner, inst_copy = stage / 'macho-inventory', stage / 'installer.img'
    scanner.write_bytes(scanner_bytes)
    scanner.chmod(0o755)
    inst_copy.write_bytes(image)
    return inst_copy, files['installer.img']['sha256'], scanner, hashlib.sha256(scanner_bytes).hexdigest()


def _check_port_helpers(build_volumes):
    for rel in PORT_PARITY_FILES:
        proj_file, port_file = PROJECT / rel, PORT / rel
        _need(proj_file.is_file() and not proj_file.is_symlink()
              and port_file.is_file() and not port_file.is_symlink()
              and proj_file.read_bytes() == port_file.read_bytes(), f'port helper mismatch: {rel}')
    board_file = PROJECT / 'boards/piano/board.toml'
    _need(board_file.is_file() and not board_file.is_symlink(), 'missing or invalid piano board.toml')
    expected = tomllib.loads(board_file.read_text(encoding='utf-8'))
    for key in ('adt', 'chosen', 'string', 'owner-preboot-uuid'):
        expected = expected.get(key) if isinstance(expected, dict) else None
    uuids = getattr(build_volumes, 'UUID', None)
    actual = uuids.get('Preboot') if isinstance(uuids, dict) else None
    _need(isinstance(expected, str) and bool(UUID_RE.fullmatch(expected))
          and isinstance(actual, str) and bool(UUID_RE.fullmatch(actual))
          and actual == expected, 'port Preboot UUID mismatch')


def _stage_apple(stage):
    apple_root = INPUT / 'apple'
    src_dir = apple_root / APPLE_BUILD
    for directory in (INPUT, apple_root, src_dir):
        _need(directory.is_dir() and not directory.is_symlink(), f'invalid Apple input directory: {directory}')
    lock = tomllib.loads((PROJECT / 'pins/apple.lock.toml').read_text(encoding='utf-8'))
    members = {}
    for member in lock.get('member', []):
        if member.get('source') == APPLE_BUILD and member.get('component') in APPLE_COMPONENTS:
            comp = member['component']
            _need(comp not in members, f'duplicate Apple pin component: {comp}')
            members[comp] = member
    _need(set(members) == APPLE_COMPONENTS, 'missing Apple pin components')
    cache = Path(stage) / 'apple'
    cache.mkdir()
    images, seen_names = {}, set()
    for comp in sorted(APPLE_COMPONENTS):
        member = members[comp]
        if comp in APPLE_PLAIN:
            name, expected_size, expected_sha = member.get('plain'), member.get('plain_bytes'), member.get('plain_sha256')
        else:
            name, expected_size, expected_sha = member.get('file'), member.get('bytes'), member.get('sha256')
        _need(isinstance(name, str) and bool(name) and name not in ('.', '..')
              and '/' not in name and '\\' not in name and '\x00' not in name and Path(name).name == name,
              f'unsafe Apple member filename: {name!r}')
        _need(name not in seen_names, f'duplicate Apple member filename: {name}')
        seen_names.add(name)
        _need(type(expected_size) is int and expected_size > 0
              and isinstance(expected_sha, str) and bool(SHA256_RE.fullmatch(expected_sha)),
              f'invalid Apple pin metadata: {comp}')
        src = src_dir / name
        try:
            st = os.lstat(src)
        except OSError as exc:
            raise ValueError(f'missing Apple input: {comp}') from exc
        _need(stat.S_ISREG(st.st_mode) and st.st_size == expected_size, f'invalid Apple input file: {comp}')
        dst = cache / name
        shutil.copyfile(src, dst)
        dst_st = os.lstat(dst)
        _need(stat.S_ISREG(dst_st.st_mode) and dst_st.st_size == expected_size and _sha256_file(dst) == expected_sha,
              f'staged Apple input mismatch: {comp}')
        images[comp] = dst
    return cache, images


def _check_disk(system_disk, build_volumes, trust_gate, vol_tools, expected_bytes, disk):
    disk = Path(disk)
    _need(disk.is_file() and not disk.is_symlink() and disk.stat().st_size == expected_bytes, 'disk.img missing or wrong size')
    with disk.open('rb') as fh:
        for offset, expected in system_disk.gpt(expected_bytes):
            fh.seek(offset)
            _need(fh.read(len(expected)) == expected, f'GPT mismatch at offset {offset}')
    layout, vt, uuids = system_disk.volumes(disk, vol_tools.mkapfs()), system_disk.volume_tools(), build_volumes.UUID
    isc_vols, main_vols = layout['isc']['volumes'], layout['main']['volumes']
    isc, main = {v['role']: v for v in isc_vols}, {v['role']: v for v in main_vols}
    expected_isc = {vt.ROLES[c]: uuids[n] for n, c in system_disk.ISC_VOLUMES.items()}
    _need(len(isc_vols) == len(isc) and {r: v['uuid'] for r, v in isc.items()} == expected_isc, 'unexpected iSC volume roles or UUIDs')
    _need(len(main_vols) == len(main) and set(main) == set(trust_gate.VOLUME_ROLES.values())
          and main[0x1]['group'] == main[0x40]['group'] == main[0x40]['uuid'] == uuids['Data']
          and main[0x10]['uuid'] == uuids['Preboot'] and main[0x8]['uuid'] == uuids['VM'],
          'unexpected main container volume roles or UUIDs')
    with tempfile.TemporaryDirectory(prefix='.apfsck-', dir=disk.parent) as tmp:
        for name in ('isc', 'main'):
            window, offset, size = Path(tmp) / f'{name}.img', layout[name]['offset'], layout[name]['size']
            try:
                subprocess.run(['dd', f'if={disk}', f'of={window}', 'bs=1048576', f'skip={offset}', f'count={size}',
                                'iflag=skip_bytes,count_bytes', 'conv=sparse,excl', 'status=none'], check=True)
                _need(window.stat().st_size == size, f'apfsck window size mismatch: {name}')
                # 600 s native apfsck cap matches c82872b tests/image/test_system_disk.py:431,1671-1673.
                subprocess.run([str(vol_tools.apfsck()), str(window)], check=True, timeout=600)
            finally:
                window.unlink(missing_ok=True)
    return layout


def _prepare_disk(system_disk, build_volumes, trust_gate, vol_tools, expected_bytes, disk_sha256, scan_dir):
    src, disk = INPUT / 'disk.img', scan_dir / 'disk.img'
    _need(src.is_file() and not src.is_symlink() and src.stat().st_size == expected_bytes, 'input disk.img missing or wrong size')
    subprocess.run(['cp', '--sparse=always', '--', str(src), str(disk)], check=True)
    _need(disk.stat().st_size == expected_bytes and _sha256_file(disk) == disk_sha256, 'staged disk.img size or digest mismatch')
    return disk, _check_disk(system_disk, build_volumes, trust_gate, vol_tools, expected_bytes, disk)


def _crosscheck_bundle(bundle, identity, disk_bytes, store_bytes, disk_sectors, android_gib,
                       packed_sha, inst_sha, captured_fw, fw_cache):
    verified = _load('tools/build-support/release_manifest.py')['verify_release_manifest'](bundle)
    params = dict(layout=LAYOUT, disk_sectors=disk_sectors, disk_bytes=disk_bytes, store_bytes=store_bytes, android_gib=android_gib)
    _need(verified['version'] == identity['version'] and verified['revision'] == identity['commit'][:12]
          and verified['board'] == 'piano' and verified.get('build_params') == params, 'BUILD-MANIFEST.json mismatch')
    install = json.loads((bundle / 'install.json').read_text(encoding='utf-8'))
    ver_doc = json.loads((bundle / 'VERSION').read_text(encoding='utf-8'))
    root_sha = install.get('root_code_sha256')
    ver_keys = ('version', 'disk_bytes', 'project_sha256', 'root_code_sha256', 'esp_firmware_sha256')
    _need(install.get('format') == 2 and install.get('layout') == LAYOUT and install.get('version') == identity['version']
          and install.get('disk_bytes') == disk_bytes and install.get('store_bytes') == store_bytes
          and install.get('project_sha256') == packed_sha and isinstance(root_sha, str) and bool(SHA256_RE.fullmatch(root_sha))
          and ver_doc == {k: install.get(k) for k in ver_keys}, 'install.json/VERSION mismatch')
    fw_raw = (bundle / 'esp-firmware.json').read_bytes()
    fw_rec = fw_cache['parse_inventory'](fw_raw, fw_cache['pins']())
    _need(install.get('esp_firmware_sha256') == hashlib.sha256(fw_raw).hexdigest()
          and fw_rec['files'] == {e['path']: e['sha256'] for e in captured_fw}
          and ('sizes' not in fw_rec or fw_rec['sizes'] == {e['path']: e['size'] for e in captured_fw}), 'firmware inventory mismatch')
    files = install.get('files', {})
    expected_names = {**ROLE_NAMES, **{f'esp_firmware_{i:02}': f'esp-firmware-{i:02}.bin' for i in range(len(captured_fw))}}
    _need(isinstance(files, dict) and {r: e.get('name') for r, e in files.items() if isinstance(e, dict)} == expected_names
          and set(expected_names.values()) == set(verified['files']) and files['installer']['sha256'] == inst_sha
          and all(files[f'esp_firmware_{i:02}']['bytes'] == fw['size'] and files[f'esp_firmware_{i:02}']['sha256'] == fw['sha256']
                  for i, fw in enumerate(captured_fw)), 'install.json files/roles mismatch')
    for e in files.values():
        m = verified['files'][e['name']]
        _need(e['bytes'] == m['size'] and e['sha256'] == m['sha256'], f"digest/size mismatch: {e['name']}")


def _assemble(*, mode, sums_sha256, manifest_sha256, disk_sha256, disk_sectors, android_gib, mapped_root=False):
    _need(mode in ('prebuilt', 'apple'), f'invalid assembly mode: {mode!r}')
    _need(not mapped_root or mode == 'apple', 'mapped_root requires apple mode')
    if mode == 'apple':
        _check_contract(sums_sha256, manifest_sha256, None, disk_sectors, android_gib, require_disk_sha256=False)
    else:
        _check_contract(sums_sha256, manifest_sha256, disk_sha256, disk_sectors, android_gib)
    apfs_vm, trust_gate, system_disk, build_volumes = _load_port_modules()
    build, tablet, prebuilt = _load('tools/build'), _load('tools/build-support/tablet.py'), _load('tools/build-support/prebuilt.py')
    desktop, fw_cache = _load('tools/build-support/desktop.py'), _load('tools/build-support/firmware_cache.py')
    layout_mod, apple_trust = _load('tools/installer/layout.py'), _load('image/apple_trust.py')
    version = (PROJECT / 'VERSION').read_text().strip()
    _need(_load('tools/project_identity.py')['version_parts'](version)[1] != 'dev' and build['PIN']['desktop_collection']['build'] == APPLE_BUILD, 'invalid checkout/build')
    helpers = build['_prebuilt_helpers']()
    identity = prebuilt['_identity'](helpers)
    _need(identity['board'] == 'piano' and identity['version'] == version and bool(re.fullmatch(r'[0-9a-f]{40}', identity['commit'])), 'invalid release identity')
    dist, sums = INPUT / 'dist', INPUT / 'dist' / prebuilt['SUMS_NAME']
    _need(sums.is_file() and not sums.is_symlink() and sums.stat().st_size <= prebuilt['LIMITS'][prebuilt['SUMS_NAME']], 'PREBUILT-SHA256SUMS missing')
    sums_bytes = sums.read_bytes()
    _need(hashlib.sha256(sums_bytes).hexdigest() == sums_sha256, 'PREBUILT-SHA256SUMS mismatch')
    sizes = dict(disk_sectors=disk_sectors, android_gib=android_gib)
    disk_bytes, store_bytes = layout_mod['disk_capacity_mib'](LAYOUT, **sizes) * MIB, layout_mod['macos_bytes'](LAYOUT, **sizes)
    fw_root = INPUT / 'piano-firmware'
    captured_fw = fw_cache['bundle_inventory'](fw_root, required=True)
    build_out, stage = WORK / 'build', Path(tempfile.mkdtemp(prefix='.arm64-bundle-', dir=WORK))
    old_umask = os.umask(0o077)
    try:
        for sub in ('prebuilt-inputs', 'scan', 'inventory', 'project'):
            (stage / sub).mkdir()
        prebuilt['hydrate'](dist, stage / 'prebuilt-inputs', build_out, helpers, expected_identity=identity)
        inst_copy, inst_sha, scanner, scanner_sha = _verify_installer(identity, prebuilt, manifest_sha256, stage, sums_bytes)
        vol_tools = apfs_vm.Arm64VolumeTools(stage / 'vol-tools', INPUT / 'kit')
        inv_tools = apfs_vm.Arm64InventoryTools(stage / 'inv-tools', INPUT / 'kit', scanner, scanner_sha)
        scan_dir, inv_dir = stage / 'scan', stage / 'inventory'
        empty_recipe = stage / 'empty-recipe.toml'
        empty_recipe.write_text('', encoding='utf-8')
        if mode == 'apple':
            _check_port_helpers(build_volumes)
            apple_cache, images = _stage_apple(stage)
            profile = desktop['desktop_recipe'](build_out, empty_recipe, tablet['desktop_dir'](build_out), firmware_root=fw_root)
            recipe_data = tomllib.loads(profile.read_text(encoding='utf-8'))
            _need(not recipe_data.get('settings'), 'empty recipe must not set account or settings')
            recipe_data['base'] = profile.parent
            work_disk, disk_tmp = scan_dir / 'disk.img', stage / 'disk' / 'tmp'
            disk_tmp.mkdir(parents=True)
            pop_kw = {'mapped_root': True} if mapped_root else {}
            build_volumes._populate_system(vol_tools, work_disk, disk_bytes, images.__getitem__, recipe_data, False, tmp=disk_tmp, **pop_kw)
            disk_layout = _check_disk(system_disk, build_volumes, trust_gate, vol_tools, disk_bytes, work_disk)
        else:
            work_disk, disk_layout = _prepare_disk(system_disk, build_volumes, trust_gate, vol_tools, disk_bytes, disk_sha256, scan_dir)
            profile = desktop['desktop_recipe'](build_out, empty_recipe, tablet['desktop_dir'](build_out), firmware_root=fw_root)
            apple_cache, images = INPUT / 'apple' / APPLE_BUILD, None
        packed, seed = tablet['project_image'](vol_tools, profile, stage / 'project'), scan_dir / 'scratch-disk.img'
        system_disk.empty_seed(seed, disk_bytes)
        apple_blob = apple_trust['apple_bundle'](
            apple_cache,
            [m for m in tomllib.loads((PROJECT / 'pins/apple.lock.toml').read_text())['member'] if m['source'] == APPLE_BUILD])
        inventory = trust_gate.scan(work_disk, seed, inv_dir, scanner, project_image=packed, tools=inv_tools, layout=disk_layout)
        (inv_dir / 'root-inventory.json').replace(work_disk.parent / 'root-inventory.json')
        trust = scan_dir / 'graphics.trustcache'
        trust.write_bytes(trust_gate.make_trust(inventory['records'], apple_blob))
        dc_dst = build_out / 'driver-inputs/desktop_collection.bin'
        if mode == 'apple':
            tablet['base_collection'](images['KernelCache'], build_out)
        else:
            dc_src = INPUT / 'desktop_collection.bin'
            _need(dc_src.is_file() and not dc_src.is_symlink(), 'desktop_collection.bin missing')
            dc_dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(dc_src, dc_dst)
        _need(dc_dst.is_file() and not dc_dst.is_symlink() and _sha256_file(dc_dst) == build['PIN']['desktop_collection']['sha256'],
              'staged desktop_collection.bin mismatch')
        subprocess.run([sys.executable, str(PROJECT / 'tools/build-support/collection.py'), '--persistent-data'], check=True, cwd=str(BUILD_LINK / 'builder'))
        payload, uefi_esp = tablet['boot_files'](build, build_out, work_disk, inv_dir / 'inventory.json', seed, trust, packed, disk_layout, stage / 'boot')
        _need(trust_gate.gate(inventory, work_disk, seed, [payload], project_image=packed), 'trust_gate failed on BOOT.BIN')
        esp_stage, bundle_stage = stage / 'esp', stage / 'bundle'
        fw_cache['stage_esp'](fw_root, esp_stage)
        _need(fw_cache['resolve'](esp_stage / 'EFI/DARWIN/firmware/current', require_index=True) == captured_fw, 'owner firmware changed')
        (esp_stage / 'EFI/UniXNU').mkdir(parents=True, exist_ok=True)
        shutil.copyfile(build_out / 'UniXNU.efi', esp_stage / 'EFI/UniXNU/UniXNU.efi')
        subprocess.run([sys.executable, str(PROJECT / 'tools/installer-pack'), '--native', '--require-firmware',
                        '--inputs', str(INPUT), '--installer-image', str(inst_copy), '--disk', str(work_disk),
                        '--payload', str(payload), '--stage0', str(build_out / 'stage0.bin'), '--uefi-esp', str(uefi_esp),
                        '--esp-files', str(esp_stage), '--layout', LAYOUT, '--disk-sectors', str(disk_sectors),
                        '--android-gib', str(android_gib), '--version', identity['version'], '--output', str(bundle_stage)], check=True)
        _crosscheck_bundle(bundle_stage, identity, disk_bytes, store_bytes, disk_sectors, android_gib, _sha256_file(packed), inst_sha, captured_fw, fw_cache)
        return bundle_stage.rename(WORK / 'bundle')
    finally:
        os.umask(old_umask)
        shutil.rmtree(stage, ignore_errors=True)
        shutil.rmtree(build_out, ignore_errors=True)


def assemble(*, sums_sha256, manifest_sha256, disk_sha256, disk_sectors, android_gib):
    """Assemble a verified private piano android-macos bundle into /work/bundle."""
    return _assemble(mode='prebuilt', sums_sha256=sums_sha256, manifest_sha256=manifest_sha256,
                     disk_sha256=disk_sha256, disk_sectors=disk_sectors, android_gib=android_gib)


def assemble_from_apple(*, sums_sha256, manifest_sha256, disk_sectors, android_gib, mapped_root=False):
    """Assemble a verified private piano android-macos bundle from pinned raw Apple inputs into /work/bundle."""
    return _assemble(mode='apple', sums_sha256=sums_sha256, manifest_sha256=manifest_sha256,
                     disk_sha256=None, disk_sectors=disk_sectors, android_gib=android_gib, mapped_root=mapped_root)
