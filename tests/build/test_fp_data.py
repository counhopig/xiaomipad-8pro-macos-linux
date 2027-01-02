# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the tablet's Data job with generated inputs and no APFS device."""
from contextlib import nullcontext
import os
from pathlib import Path
import runpy
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
SUPPORT = ROOT / 'tools/build-support'
sys.path.insert(0, str(ROOT / 'tools/installer'))
import owner_inputs
desktop = runpy.run_path(str(SUPPORT / 'desktop.py'))
tablet = runpy.run_path(str(SUPPORT / 'tablet.py'))


class PrivateData(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.object(owner_inputs, 'OWNER', self.work))
        self.enterContext(patch.dict(os.environ, PIANO_PUBLIC_PREBUILT='0'))
        self.job = self.enterContext(patch.object(tablet['apfs_vm'], 'volume_job'))

    def test_public_and_missing_never_mount_data(self):
        collect = Mock(return_value=nullcontext(None))
        with patch.dict(os.environ, PIANO_PUBLIC_PREBUILT='1'):
            desktop['install_fingerprint'](None, None, collect, self.work)
        collect.assert_not_called()
        desktop['install_fingerprint'](None, None, collect, self.work)
        collect.assert_called_once()
        self.job.assert_not_called()

    def test_private_data_only(self):
        fixtures = runpy.run_path(str(ROOT / 'tests/installer/test_fp_extract.py'))
        files = {**fixtures['EXPECTED'], 'fingerprint_version': b'VERS', 'gfpia.mdt': fixtures['pil']()}
        owner = self.work / 'fingerprint'
        owner.mkdir()
        for name, data in files.items():
            (owner / name).write_bytes(data)
        base = 'private/var/piano/fingerprint'
        data_root = self.work / 'Data'
        (data_root / 'private/var').mkdir(parents=True)

        def mounted(tools, name, container, volume, script, log, inputs):
            self.assertEqual((container, volume), ('system', 1))
            archive, kind = inputs['assets']
            self.assertEqual(kind, 'file')
            self.assertEqual(stat.S_IMODE(archive.stat().st_mode), 0o600)
            with tarfile.open(archive) as tar:
                self.assertEqual(set(tar.getnames()), {base, *(base + '/' + n for n in files)})
                for item in tar:
                    self.assertEqual((item.uid, item.gid, item.mode), (0, 0, 0o700 if item.isdir() else 0o600))
                    if item.isfile():
                        self.assertEqual(tar.extractfile(item).read(), files[Path(item.name).name])
            if os.geteuid() == 0 or shutil.which('fakeroot'):
                prefix = [] if os.geteuid() == 0 else ['fakeroot']
                shell = ['busybox', 'sh'] if shutil.which('busybox') else ['sh']
                subprocess.run([*prefix, *shell, '-ec', script], env=dict(os.environ, assets=str(archive)),
                               check=True, cwd=data_root)
                self.check_provisioning(data_root, base, files)
                for filename, content in files.items():
                    path = data_root / base / filename
                    self.assertEqual(path.read_bytes(), content)

        with patch.dict(os.environ, PIANO_PUBLIC_PREBUILT='1'):
            desktop['install_fingerprint'](None, 'system', owner_inputs.fingerprint, self.work)
        self.job.assert_not_called()
        self.job.side_effect = mounted
        desktop['install_fingerprint'](None, 'system', owner_inputs.fingerprint, self.work)
        self.job.assert_called_once()
        self.assertEqual(set(self.work.iterdir()), {owner, data_root})
        project = self.work / 'project.tar'
        tablet['build_volumes'].overlay(project, 'Project', {}, {}, {})
        esp = self.work / 'esp'
        boot = self.work / 'BOOT.BIN'
        boot.write_bytes(b'boot')
        (self.work / 'UniXNU.efi').write_bytes(b'efi')
        tablet['esp_tree'](esp, 'android-macos', self.work, boot, {}, {})
        for path in (project, *esp.rglob('*')):
            if path.is_file():
                for content in files.values():
                    self.assertNotIn(content, path.read_bytes())

    def check_provisioning(self, root, base, files):
        install = runpy.run_path(str(ROOT / 'userland/fingerprint/tests/test_install.py'))
        work = root / 'manual'
        work.mkdir()
        install['sandbox'](work)
        install['fixtures'](work / 'assets')
        for path in ('private/etc/pam.d', 'Library/LaunchAgents', 'Library/LaunchDaemons'):
            (root / path).mkdir(parents=True)
        for name in ('piano_fpd', 'piano-fp-cli', 'piano_lock_agent', 'pam_piano_fp.so'):
            (work / name).write_bytes(b'#!/bin/sh\nexit 0\n')
        for path in (root, root / 'private', root / 'private/var'):
            path.chmod(0o755)
        directory = root / base
        for provisioned in (False, True):
            if provisioned:
                subprocess.run(['bash', work / 'install.sh', 'test', work, work / 'assets', 'none'],
                               env=dict(root=str(root), uuid_mock=install['UUID'], failure=''), check=True)
            for parent in (directory.parent, directory):
                self.assertEqual(stat.S_IMODE(parent.stat().st_mode), 0o711)
            for name in files:
                self.assertEqual(stat.S_IMODE((directory / name).stat().st_mode), 0o600)
            if provisioned:
                for name in ('piano_lock_agent', 'piano-fp-cli'):
                    self.assertEqual(stat.S_IMODE((directory / 'bin' / name).stat().st_mode), 0o755)
            self.check_owner_access(root, base, files, provisioned)

    def check_owner_access(self, root, base, files, provisioned):
        # Exercise kernel access checks where subordinate UID mappings are available.
        if not (sys.platform == 'linux' and shutil.which('unshare') and shutil.which('setpriv')):
            return
        user = ['unshare', '-Ur', '--map-auto', 'setpriv', '--reuid=501', '--regid=501', '--clear-groups']
        if subprocess.run([*user, 'true'], stderr=subprocess.DEVNULL).returncode:
            return
        subprocess.run([*user, sys.executable, '-I', '-c', """
import os, sys
os.chdir(sys.argv[1])
assert os.getuid() == 501 and not os.access('.', os.R_OK)
for name in sys.argv[2:]:
    assert os.stat(name).st_uid == 0
    try:
        open(name, 'rb')
    except PermissionError:
        continue
    raise AssertionError(name)
""", base, *files], cwd=root, check=True)
        if provisioned:
            for name in ('piano_lock_agent', 'piano-fp-cli'):
                subprocess.run([*user, f'{base}/bin/{name}'], cwd=root, check=True)
