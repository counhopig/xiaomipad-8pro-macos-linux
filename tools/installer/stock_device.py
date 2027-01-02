# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Private, read-only stock collection in the piano RAM installer."""
from contextlib import contextmanager, ExitStack
import errno
import fcntl
import io
import json
import os
from pathlib import Path
import re
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve()
sys.path[:0] = [str(HERE.parent), str(HERE.parents[1])]
import lp_metadata as lp
import stock_schema as stock
from stock_schema import need

RUN = Path('/run/sensors')
MODULES = Path('/lib/modules')
CONTROL = Path('/dev/mapper/control')
# Linux UAPI linux/dm-ioctl.h, arm64 _IOWR(0xfd, command, struct dm_ioctl).
DM_HEADER = struct.Struct('<10IQ128s129s7x')
DM_TARGET = struct.Struct('<QQiI16s')
DM_CREATE, DM_REMOVE, DM_RESUME, DM_LOAD = 3, 4, 6, 9
DM_READONLY = 1


def command(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout.strip()


def module(name):
    path = MODULES / (name + '.ko')
    if path.is_file() and not (Path('/sys/module') / name.replace('-', '_')).exists():
        command('insmod', path)


def source(label, disk, number=None, size=None, optional=False):
    """Reject duplicate labels, USB namesakes and writable mounts, including on other LUNs."""
    matches = []
    for event in Path('/sys/class/block').glob('*/uevent'):
        fields = dict(line.split('=', 1) for line in event.read_text().splitlines() if '=' in line)
        if fields.get('PARTNAME') == label:
            matches.append(event.parent.resolve())
    if optional and not matches:
        return None
    need(len(matches) == 1, 'Missing or duplicate stock partition')
    node, = matches
    need(node.parent.name == Path(disk).name and 'usb' not in str(node)
         and (number is None or int((node / 'partition').read_text()) == number)
         and (size is None or int((node / 'size').read_text()) * lp.SECTOR == size), 'Unexpected stock partition')
    dev = Path('/dev') / node.name
    need(stat.S_ISBLK(dev.stat().st_mode) and dev == (Path('/dev/disk/by-partlabel') / label).resolve(),
         'Unexpected partition alias')
    devno = (node / 'dev').read_text().strip()
    for line in Path('/proc/self/mountinfo').read_text().splitlines():
        fields = line.split()
        need(fields[2] != devno or 'ro' in fields[5].split(','), 'Stock partition mounted writable')
    if label in ('boot_a', 'boot_b'):
        return dev  # Only inspect GPT attributes, never open or change a boot partition.
    command('blockdev', '--setro', dev)
    need(command('blockdev', '--getro', dev) == '1', 'Cannot protect stock partition')
    return dev


def slot_for(args, active):
    hints = re.findall(r'(?:^|\s)androidboot\.slot(?:_suffix)?\s*=\s*"?_?([^"\s]+)', args)
    need(len(active) == 1 and active[0] in ('a', 'b') and all(h == active[0] for h in hints),
         'Missing or ambiguous active slot')
    return active[0]


def active_slot(cfg, cmdline):
    active = []
    for suffix in ('a', 'b'):
        dev = source('boot_' + suffix, cfg['boot_disk'])
        number = (Path('/sys/class/block') / dev.name / 'partition').read_text().strip()
        info = command('sgdisk', '--info=' + number, cfg['boot_disk'])
        flags = int(re.search(r'Attribute flags:\s*([0-9a-fA-F]+)', info)[1], 16)
        if flags & (1 << 50):  # Qualcomm ABL attributes, also checked by boot_slot.mark
            need(not flags & (1 << 55), 'Active slot marked unbootable')
            active.append(suffix)
    if Path('/proc/bootconfig').exists():
        cmdline += '\n' + Path('/proc/bootconfig').read_text()
    return slot_for(cmdline, active)


def check_merge(message):
    # AOSP bootloader_message.h, misc_virtual_ab_message at SYSTEM_SPACE_OFFSET_IN_MISC.
    need(len(message) == 64, 'Short Virtual A/B message')
    if any(message):
        version, magic, status = struct.unpack_from('<BIB', message)
        need(version == 2 and magic == 0x56740ab0 and status == 0, 'Unknown or unfinished Virtual A/B merge')


def mapper():
    module('dm-mod')
    dev = Path('/sys/class/misc/device-mapper/dev')
    if not CONTROL.exists() and dev.exists():
        major, minor = map(int, dev.read_text().split(':'))
        CONTROL.parent.mkdir(exist_ok=True)
        os.mknod(CONTROL, stat.S_IFCHR | 0o600, os.makedev(major, minor))


def dm(name, operation, table=b'', count=0):
    flags = DM_READONLY if operation in (DM_CREATE, DM_LOAD) else 0
    if operation == DM_REMOVE:
        # DM_DEFERRED_REMOVE releases the map on last close even if the killed
        # worker is still dropping its private mounts (linux/dm-ioctl.h).
        flags = 1 << 17
    header = DM_HEADER.pack(4, 0, 0, DM_HEADER.size + len(table), DM_HEADER.size, count, 0, flags,
                            0, 0, 0, name.encode(), b'')
    request = bytearray(header + table)
    with CONTROL.open('rb', buffering=0) as control:
        fcntl.ioctl(control, 0xc000fd00 | DM_HEADER.size << 16 | operation, request)
    return DM_HEADER.unpack_from(request)[10]


def dm_targets(part, devno):
    table = bytearray()
    for start, length, physical in part.linear():
        params = f'{devno} {physical}'.encode() + b'\0'
        params += bytes(-len(params) % 8)
        table += DM_TARGET.pack(start, length, 0, DM_TARGET.size + len(params), b'linear') + params
    return table


@contextmanager
def mapped(stream, part, name):
    with ExitStack() as cleanup:
        if CONTROL.exists():
            device = os.fstat(stream.fileno()).st_rdev
            table = dm_targets(part, f'{os.major(device)}:{os.minor(device)}')
            number = dm(name, DM_CREATE)
            cleanup.callback(dm, name, DM_REMOVE)
            dm(name, DM_LOAD, table, len(part.extents))
            dm(name, DM_RESUME)
            node = Path(f'/dev/dm-{os.minor(number)}')
            need(node.stat().st_rdev == number, 'Unexpected DM device')
        else:
            # linux/loop.h: LOOP_CONFIGURE binds a single bounded extent atomically,
            # with LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR on last close.
            offset = part.offset
            with open('/dev/loop-control', 'rb', buffering=0) as ctl:
                node = Path('/dev/loop' + str(fcntl.ioctl(ctl, 0x4c82)))
            loop = cleanup.enter_context(node.open('rb', buffering=0))
            config = struct.pack('<II24xQQ12xI240x', stream.fileno(), 0, offset, part.size, 1 | 4)
            fcntl.ioctl(loop, 0x4c0a, config)
        need(command('blockdev', '--getro', node) == '1'
             and int(command('blockdev', '--getsize64', node)) == part.size, 'Invalid logical mapping')
        yield node


@contextmanager
def mount(device, root, kind):
    root.mkdir(mode=0o700, exist_ok=True)
    opts = 'ro,noload' if kind == 'ext4' else 'ro'
    command('mount', '-t', kind, '-o', opts + ',nodev,nosuid,noexec', device, root)
    try:
        yield root
    finally:
        command('umount', root)


def probe_fs(node):
    with node.open('rb', buffering=0) as source_file:
        page = source_file.read(lp.PAGE)
    kind = lp.filesystem(page)
    need(command('blkid', '-p', '-o', 'value', '-s', 'TYPE', node) == kind, 'Filesystem probes disagree')
    if kind == 'ext4':
        # ext4 superblock: s_state (ERROR_FS), s_feature_incompat (RECOVER).
        need(not struct.unpack_from('<H', page, 1024 + 58)[0] & 2
             and not struct.unpack_from('<I', page, 1024 + 96)[0] & 4, 'Stock filesystem needs recovery')
    return kind


def socinfo():
    module('socinfo')
    debug = Path('/sys/kernel/debug')
    with ExitStack() as cleanup:
        if not os.path.ismount(debug):
            cleanup.enter_context(mount('debugfs', debug, 'debugfs'))
        for tag, root, names in (
                ('SOC0', Path('/sys/devices/soc0'), ('soc_id', 'revision')),
                ('SOCINFO', debug / 'qcom_socinfo',
                 ('hardware_platform', 'hardware_platform_subtype', 'platform_version'))):
            for key in names:
                value = (root / key).read_text().strip()
                need(re.fullmatch(r'[0-9]+(?:\.[0-9]+)?', value), 'Invalid SoC identity')
                print(tag, key, value)


def collect_tree(root, rom):
    # Mounts are private and immutable. Do not even enumerate an unapproved subtree.
    files = {}
    remaining = stock.MAX_PACK

    def visit(path):
        nonlocal remaining
        rel = path.relative_to(root).as_posix()
        need(not path.is_symlink() and stock.allowed(rel, rom, path.is_dir()), 'Unsafe sensor tree')
        if path.is_dir():
            for child in path.iterdir():
                visit(child)
        else:
            need(len(files) < stock.MAX_ENTRIES, 'Too many sensor files')
            if rom:
                base, local = rel.split('/', 1)
                data = stock.read_file(root / base, local, remaining)
            else:
                data = stock.read_file(root, rel, remaining)
            remaining -= len(data)
            files[rel] = data

    def directory(path):
        for item in reversed((path, *path.parents)):
            if item.is_relative_to(root):
                need(not item.is_symlink() and item.is_dir(), 'Missing or unsafe sensor directory')

    if rom:
        for folder in (root / stock.ODM, root / stock.VENDOR / 'config'):
            directory(folder)
            for child in folder.iterdir():
                if child.name.endswith('.json') or (child.name == 'json.lst' and folder == root / stock.ODM):
                    visit(child)
        for filename in stock.VENDOR_FILES:
            item = root / stock.VENDOR / filename
            if item.is_symlink() or item.exists():
                visit(item)
        need(files.get(stock.ODM + 'json.lst') and files.get(stock.VENDOR + 'sns_reg_config'),
             'Missing stock sensor list or registry configuration')
    else:
        registry = root / stock.REGISTRY
        directory(registry)
        visit(registry / 'registry')
        need(files, 'Empty persist registry')
        for filename in stock.OPTIONAL:
            item = registry / filename
            if item.is_symlink() or item.exists():
                visit(item)
    need(len(set(map(str.casefold, files))) == len(files), 'Case-colliding sensor files')
    return files


def archive(path, files):
    with tarfile.open(path, 'x', format=tarfile.USTAR_FORMAT) as tar:
        for name, data in sorted(files.items()):
            entry = tarfile.TarInfo(name)
            entry.size, entry.mode = len(data), 0o600
            tar.addfile(entry, io.BytesIO(data))


def probe_panels(root):
    # The INI location is not yet qualified. Limit probes to known firmware and config directories.
    for panel in ('boe', 'csot'):
        firmware = f'novatek_nt36532_piano_fw_{panel}.bin'
        ini = f'piano_nova_{panel}_thp_config.ini'
        for kind, filename in (('panel', firmware), ('thp', ini)):
            present = False
            for base in ('vendor', 'odm'):
                for folder in ('firmware', 'etc', 'etc/touch'):
                    path = root / base / folder / filename
                    if all(not p.is_symlink() for p in (*path.parents, path)) and path.is_file():
                        present = True
            print(kind, panel, 'present' if present else 'not-found')


def protected(cfg, label, optional=False):
    part, = [p for p in cfg['protected'] if p['name'] == label]
    size = (part['last'] - part['first'] + 1) * cfg['sector_bytes']
    dev = source(label, cfg['disk'], part['number'], size, optional)
    if dev:
        info = command('sgdisk', '--info=' + str(part['number']), cfg['disk'])
        need(part['type'] in info and int((Path('/sys/class/block') / dev.name / 'start').read_text())
             * lp.SECTOR == part['first'] * cfg['sector_bytes'], 'Unexpected protected partition')
    return dev


def collect(action, work, prefix):
    fingerprint = action == 'collect-fingerprint'
    probe = action in ('stock-probe', 'probe-stock')
    firmware = action in ('collect-stock', 'collect-owner')
    touch = action in ('collect-touch', 'collect-owner')
    cfg = json.loads(Path('/etc/stock-board.json').read_bytes())
    abl = Path('/sys/firmware/devicetree/base/chosen/piano,abl-bootargs')
    cmdline = abl.read_bytes().rstrip(b'\0').decode() if abl.exists() else Path('/proc/cmdline').read_text()
    model = Path('/sys/firmware/devicetree/base/model').read_bytes().rstrip(b'\0').decode()
    need((model in cfg['model_names'] or any(s in model for s in cfg['model_substrings']))
         and all(t in cmdline.split() for t in cfg['cmdline_match']), 'Wrong installer target')
    module('socinfo')
    need(Path('/sys/devices/soc0/soc_id').read_text().strip() == '639', 'Wrong piano SoC')
    if not probe and not firmware and not touch:
        if not fingerprint:
            socinfo()
        persist = source('persist', **cfg['persist'])
        need(probe_fs(persist) == 'ext4', 'Unexpected persist filesystem')
        with mount(persist, work / 'persist', 'ext4') as root:
            if fingerprint:
                import fp_extract
                with fp_extract.directory(root / 'data') as fd:
                    version = fp_extract.read(fd, fp_extract.VERSION, 4)
            else:
                archive(work / 'persist.tar', collect_tree(root, False))
    super_dev = protected(cfg, 'super', optional=not probe and not firmware and not touch and not fingerprint)
    if super_dev is None:
        return
    slot = active_slot(cfg, cmdline)
    print('slot', slot)
    with protected(cfg, 'misc').open('rb', buffering=0) as stream:
        stream.seek(32 << 10)
        check_merge(stream.read(64))
    with ExitStack() as stack:
        if fingerprint:
            modem = source('modem_' + slot, cfg['boot_disk'], optional=True)
            if modem:
                stack.enter_context(mount(modem, work / 'modem', 'vfat'))
        if probe or firmware:
            for base in ('modem', 'bluetooth'):
                label = base + '_' + slot
                device = source(label, cfg['boot_disk'], optional=probe)
                print(label, 'present' if device else 'absent')
                if firmware:
                    stack.enter_context(mount(device, work / base, 'vfat'))
        stream = stack.enter_context(super_dev.open('rb', buffering=0))
        try:
            parts = lp.read_super(stream, slot)
        except ValueError as error:
            if probe and str(error) == 'Unfinished LP snapshot':
                try:
                    import snapshot_diag
                    print(snapshot_diag.report(stream, slot, cfg, work, protected, command, mount))
                except Exception:
                    print('snapshot_diag=err')
            raise
        mapper()
        module('erofs')
        for base, part in parts.items():
            node = stack.enter_context(mapped(stream, part, prefix + base))
            kind = probe_fs(node)
            if not fingerprint:
                print(part.name, kind, *part.dm_table('super'))
            stack.enter_context(mount(node, work / base, kind))
        if fingerprint:
            fp_extract.extract(work, version)
            return
        if touch:
            sys.path.insert(0, str(HERE.parents[2] / "boot/installer/thp-touch"))
            import calibration
            need(slot == 'a', 'Touch bootstrap requires slot A')
            _, panel = calibration.device()
            (work / 'electrodes').write_bytes(calibration.probe(work, panel))
        if probe:
            probe_panels(work)
        elif firmware:
            need(slot == 'a', 'Only the A-slot firmware reference is qualified')
            regions = re.findall(r'(?:^|\s)androidboot\.hwc=(\S+)', cmdline)
            need(len(regions) <= 1, 'Ambiguous hardware region')
            files, records = {}, []
            for row in stock.load()['firmware']:
                name = row['output']
                data = stock.firmware(work / row['partition'][:-2], row, regions[0] if regions else '')
                files[name] = data
                records.append(dict(path=name, **stock.identify(row, data)))
            files['COMPLETE'] = json.dumps(stock.inventory(records), sort_keys=True).encode()
            archive(work / 'firmware.tar', files)
        elif not touch:
            archive(work / 'rom.tar', collect_tree(work, True))
            print('ROM_ARCHIVE rom.tar')


def teardown(child, prefix):
    """The private namespace drops mounts and autoclear loops on exit. DM names are global."""
    if child.returncode == 0:
        return
    try:
        if child.poll() is None:
            try:
                os.killpg(child.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            finally:
                # Use the installer process reap bound from 1dbe42fb
                # (tests/installer/test_blkstream.py:219) even if device IO is stuck.
                child.wait(timeout=5)
    except (OSError, subprocess.TimeoutExpired) as error:
        print(f'WARNING Stock worker teardown failed: {error}', file=sys.stderr)
    if CONTROL.exists():
        for base in ('odm', 'vendor'):
            try:
                dm(prefix + base, DM_REMOVE)
            except OSError as error:
                if error.errno not in (errno.ENXIO, errno.ENODEV):
                    print(f'WARNING Could not remove {base} mapping: {error}', file=sys.stderr)


def run_worker(action, tmp, prefix, report):
    # A signal can arrive after fork but before Popen returns the child's PID.
    # Record cancellation through spawn and teardown. Only interrupt the guarded wait.
    waiting = False
    cancelled = None

    def cancel(signum, frame):
        nonlocal cancelled
        cancelled = signum
        if waiting:
            raise SystemExit(128 + signum)

    with ExitStack() as cleanup:
        for sig in (signal.SIGHUP, signal.SIGINT, signal.SIGTERM):
            previous = signal.signal(sig, cancel)
            cleanup.callback(signal.signal, sig, previous)
        child = subprocess.Popen(['unshare', '-m', '--propagation', 'private', sys.executable, '-IBS',
                                  HERE, action, tmp, prefix], start_new_session=True,
                                 stdout=report, stderr=subprocess.DEVNULL)
        cleanup.callback(teardown, child, prefix)
        try:
            waiting = True
            if cancelled is not None:
                raise SystemExit(128 + cancelled)
            result = child.wait(timeout=60)  # Deadline from 717ac7a6 boot/installer/device.
        finally:
            waiting = False
    if cancelled is not None:
        raise SystemExit(128 + cancelled)
    return result


def supervise(action):
    with (RUN.parent / 'stock.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if RUN.exists():
            shutil.rmtree(RUN)
        RUN.mkdir(mode=0o700)
        prefix = 'stock-' + os.urandom(8).hex() + '-'
        with tempfile.TemporaryDirectory(dir=RUN) as tmp, tempfile.TemporaryFile(dir=RUN) as report:
            result = run_worker(action, tmp, prefix, report)
            report.seek(0)
            sys.stdout.write(report.read().decode())
            need(result == 0, 'Stock read failed')
            if action in ('collect-touch', 'collect-owner'):
                (Path(tmp) / 'electrodes').replace(RUN / 'electrodes')
            for item in Path(tmp).glob('*.tar'):
                item.replace(RUN / item.name)


def collect_fingerprint(destination):
    """Return counts only. A failed optional collection never aborts installation."""
    slot = None
    try:
        import fp_extract
        with (RUN.parent / 'stock.lock').open('a') as lock, tempfile.TemporaryDirectory(dir=RUN.parent) as tmp, \
                tempfile.TemporaryFile(dir=RUN.parent) as report:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = run_worker('collect-fingerprint', tmp, 'stock-' + os.urandom(8).hex() + '-', report)
            report.seek(0)
            line = report.readline(16)
            if line in (b'slot a\n', b'slot b\n'):
                slot = chr(line[5])
            need(result == 0 and slot, 'Incomplete collection')
            counts = fp_extract.publish(Path(tmp), Path(destination))
        return dict(status='ok', slot=slot, bytes=counts)
    except Exception:
        return dict(status='warning', slot=slot, bytes={})


def main():
    try:
        os.umask(0o077)
        if sys.argv[1:2] == ['collect-fingerprint'] and len(sys.argv) != 4:
            print(json.dumps(collect_fingerprint(sys.argv[2] if len(sys.argv) == 3 else '')))
        elif len(sys.argv) == 2:
            supervise(sys.argv[1])
        else:
            collect(sys.argv[1], Path(sys.argv[2]), sys.argv[3])
    except subprocess.TimeoutExpired:
        sys.exit('Sensor read did not finish within 60 seconds')
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(str(error) if isinstance(error, ValueError) else 'Stock read unavailable')
        sys.exit(1)


if __name__ == '__main__':
    main()
