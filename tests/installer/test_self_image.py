# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the installer publisher against a temporary ESP and synthetic Android v2 images."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import fcntl
import gzip
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
import zlib

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "boot/installer/installer-self-image"
MAIN = runpy.run_path(str(SCRIPT))["main"]
TOOL = MAIN.__globals__
WRITE_V2 = runpy.run_path(str(REPO / "tools/boot-hook.py"))["write_v2_boot"]

from boot.menu import generate_unixnu_toml, installer_directory, set_installer  # noqa: E402
from boot.menu.config import main as menu_cli  # noqa: E402

NAMES = ("Image", "initramfs.img", "piano.dtb", "cmdline")
MARKER = ".installer-manifest.json"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def record(data):
    return dict(sha256=sha(data), size=len(data))


def release(version="2.0.0", compressed=False, initrd=None):
    tag = version.encode()
    kernel = bytearray(512)
    kernel[:2] = b"MZ"
    struct.pack_into("<Q", kernel, 16, len(kernel))
    kernel[56:60] = b"ARM\x64"
    kernel[64:64+len(tag)] = tag
    kernel = bytes(kernel)
    initrd = initrd or gzip.compress(b"070701" + tag, mtime=0)
    dtb = struct.pack(">10I", 0xd00dfeed, 72, 56, 72, 40, 17, 16, 0, 0, 16)
    dtb += bytes(16) + struct.pack(">4I", 1, 0, 2, 9)
    args = b"rdinit=/init cpuidle.off=1 piano.installer=1 piano.initrd_sha256=" + sha(initrd).encode()
    parts = dict(zip(NAMES, (kernel, initrd, dtb, args + b"\n")))
    image = WRITE_V2(gzip.compress(kernel, mtime=0) if compressed else kernel,
                     initrd, dtb, args, 0, (0, 0, 0, 0))
    files = {k: record(v) for k, v in parts.items()}
    files["installer.img"] = record(image)
    return image, dict(format=1, board="piano", version=version, files=files), parts


class SelfImage(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.esp = self.root / "esp"
        self.efi = self.esp / "EFI"
        self.generations = self.efi / "installer"
        self.menu = self.efi / "UniXNU/unixnu.toml"
        self.menu.parent.mkdir(parents=True)
        (self.efi / "DARWIN").mkdir()
        (self.efi / "DARWIN/BOOT.BIN").write_bytes(b"macOS fixture")
        self.before = (generate_unixnu_toml(("macos", "android"), default="android")
                       + "\n# keep this\n[[entry]]\nid = 'tools2'\ntype = 'action'\naction = 'reset'\n")
        self.before = self.before.replace("\n", "\r\n").replace('"android"\r\n', '"android"  # note\r\n')
        self.menu.write_bytes(self.before.encode())
        self.image = self.root / "installer.img"
        self.metadata = self.root / "manifest.json"
        self.sync = self.enterContext(patch("os.sync"))

    def prepare(self, version="2.0.0", compressed=False):
        image, doc, self.parts = release(version, compressed)
        self.image.write_bytes(image)
        self.pin(doc)
        return doc

    def pin(self, doc):
        self.metadata.write_bytes(json.dumps(doc, sort_keys=True).encode())
        pin = sha(self.metadata.read_bytes())
        self.generation = self.generations / (doc["version"] + "-" + pin)
        self.args = [str(self.esp), "--manifest-sha256", pin]
        self.install = self.args + ["--from", str(self.image), "--manifest", str(self.metadata)]

    def publish(self, version="2.0.0"):
        self.prepare(version)
        self.assertEqual(MAIN(self.install), 0)
        return self.generation

    def launch(self, *, action="--confirm", installed_os=b"\0\0\0\4", cmdline=None, kernel=None, dtb=None):
        meta = {"kernel_sha256": kernel or sha(self.parts["Image"]), "dtb_sha256": dtb or sha(self.parts["piano.dtb"])}
        data = {
            "/sys/firmware/devicetree/base/chosen/piano,installed-os": installed_os,
            "/etc/piano-installer.json": json.dumps(meta).encode(),
            "/proc/cmdline": cmdline or self.parts["cmdline"],
        }
        with patch.object(Path, "read_bytes", lambda path: data[str(path)]):
            return MAIN(self.args + [action])

    def test_fastboot_install_verify_and_republish(self):
        self.prepare()
        # Exercise the real executable and the actual fsync/sync path once.
        subprocess.run([sys.executable, str(SCRIPT), *self.install], check=True, cwd=self.root)
        self.assertEqual(self.menu.read_bytes(), set_installer(self.before, "EFI/installer/" + self.generation.name).encode())
        self.assertEqual(set(p.name for p in self.generation.iterdir()), {*NAMES, MARKER})
        for part, data in self.parts.items():
            self.assertEqual((self.generation / part).read_bytes(), data)
        self.assertEqual(MAIN(self.args), 0)
        with patch("os.replace", side_effect=AssertionError("unnecessary rewrite")):
            self.assertEqual(MAIN(self.install), 0)
        self.assertEqual(self.sync.call_count, 1)

    def test_gzip_kernel_and_sealed_outer_image(self):
        doc = self.prepare(compressed=True)
        image = self.image.read_bytes()
        footer = struct.pack(">4sIIQQQ28x", b"AVBf", 1, 0, len(image), len(image), 256)
        sealed = image + b"AVB0" + bytes(252) + footer
        self.image.write_bytes(sealed)
        doc["files"]["installer.img"] = record(sealed)
        self.pin(doc)
        self.assertEqual(MAIN(self.install), 0)
        self.assertEqual((self.generation / "Image").read_bytes(), self.parts["Image"])
        self.assertEqual(MAIN(self.args), 0)

    def test_manifest_and_outer_image_must_be_authenticated_before_esp_writes(self):
        self.prepare()
        self.metadata.write_bytes(self.metadata.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "manifest SHA-256"):
            MAIN(self.install)
        self.prepare()
        self.image.write_bytes(self.image.read_bytes()[:-1] + b"X")
        with self.assertRaisesRegex(ValueError, "installer.img"):
            MAIN(self.install)
        self.prepare()
        self.metadata.write_bytes(b'{"version":"2",' + self.metadata.read_bytes()[1:])
        self.install[2] = sha(self.metadata.read_bytes())
        with self.assertRaisesRegex(ValueError, "duplicate"):
            MAIN(self.install)
        self.assertFalse(self.generations.exists())
        self.assertEqual(self.menu.read_bytes(), self.before.encode())

    def test_each_file_is_required_and_checked_against_its_own_digest(self):
        for part in (*NAMES, "installer.img"):
            for damage in ("missing", "wrong size", "wrong hash"):
                with self.subTest(part=part, damage=damage):
                    doc = self.prepare()
                    if damage == "missing":
                        del doc["files"][part]
                    elif damage == "wrong size":
                        doc["files"][part]["size"] += 1
                    else:
                        doc["files"][part]["sha256"] = "f" * 64
                    self.pin(doc)
                    with self.assertRaises(ValueError):
                        MAIN(self.install)
        self.assertFalse(self.generations.exists())

    def test_rehashed_outer_image_cannot_hide_tampered_segments(self):
        for name, offset in (("Image", 4096 + 80), ("initramfs.img", 8192),
                             ("piano.dtb", 12288 + 10), ("cmdline", 64)):
            with self.subTest(name=name):
                doc = self.prepare()
                image = bytearray(self.image.read_bytes())
                image[offset] ^= 1
                self.image.write_bytes(image)
                doc["files"]["installer.img"] = record(image)
                self.pin(doc)
                with self.assertRaisesRegex(ValueError, name):
                    MAIN(self.install)
        self.assertFalse(self.generations.exists())

    def test_gzip_expansion_and_trailing_stream_are_rejected(self):
        for suffix in (b"", gzip.compress(b"extra", mtime=0)):
            _, doc, parts = release()
            compressed = gzip.compress(parts["Image"] + (b"" if suffix else bytes(8192)), mtime=0)
            image = WRITE_V2(compressed + suffix, parts["initramfs.img"], parts["piano.dtb"],
                             parts["cmdline"][:-1], 0, (0, 0, 0, 0))
            self.image.write_bytes(image)
            doc["files"]["installer.img"] = record(image)
            self.pin(doc)
            with self.assertRaisesRegex(ValueError, "gzip"):
                MAIN(self.install)

    def test_invalid_header_bounds_padding_and_kernel(self):
        image, doc, parts = release()
        mutations = [(0, b"X"), (36, bytes(4)), (40, b"\3"), (1644, bytes(4)), (24, b"\1"),
                     (1632, b"\1"), (608, b"\1"), (64, b"x" * 512), (64, b"\n"),
                     (8, bytes(4)), (16, bytes(4)), (1648, bytes(4)), (8, b"\xff"*4),
                     (4096 + len(parts["Image"]), b"\1"), (4096, b"\x1f\x8b")]
        broken = [image[:offset] + data + image[offset+len(data):] for offset, data in mutations]
        broken += [image[:128], image[:-1], image + b"junk"]
        for i, bad in enumerate(broken):
            with self.subTest(case=i):
                self.image.write_bytes(bad)
                doc["files"]["installer.img"] = record(bad)
                self.pin(doc)
                with self.assertRaises((ValueError, zlib.error)):
                    MAIN(self.install)
        self.assertFalse(self.generations.exists())

    def test_digest_consistent_but_unbootable_segments(self):
        cmdline = release()[2]["cmdline"]
        for name, bad in (("Image", bytes(64)), ("piano.dtb", bytes(40)),
                          ("cmdline", b" " + cmdline), ("cmdline", cmdline[:-1] + b" \n"),
                          ("cmdline", b"piano.installer=1\n"), ("cmdline", b"piano.installer=1 piano.initrd_sha256=bad\n")):
            with self.subTest(name=name, bad=bad):
                _, doc, parts = release()
                parts[name] = bad
                image = WRITE_V2(parts["Image"], parts["initramfs.img"], parts["piano.dtb"],
                                 parts["cmdline"][:-1], 0, (0, 0, 0, 0))
                self.image.write_bytes(image)
                doc["files"][name] = record(bad)
                doc["files"]["installer.img"] = record(image)
                self.pin(doc)
                with self.assertRaises(ValueError):
                    MAIN(self.install)
        self.assertFalse(self.generations.exists())

    def test_fat_path_checks_precede_extraction_and_publication(self):
        old = self.publish("v" * 163)
        self.assertEqual(len(f"/EFI/installer/{old.name}/initramfs.img"), 257)
        previous = self.menu.read_bytes()
        self.prepare("v" * 164)
        self.assertEqual(len(f"/EFI/installer/{self.generation.name}/initramfs.img"), 258)
        with patch.dict(TOOL, segments=lambda *_: self.fail("oversized path reached extraction")):
            with self.assertRaises(ValueError):
                MAIN(self.install)
        self.assertEqual(self.menu.read_bytes(), previous)
        self.assertEqual(list(self.generations.iterdir()), [old])

    def test_unsafe_menu_settings_abort_before_staging(self):
        old = self.publish("1.0")
        previous = self.menu.read_bytes()
        self.prepare("2.0")
        for setting in ('args = "debug"', 'confirm = "Proceed?"', "confirm = true", "enabled = false",
                        'custom = """value"""', "custom = 4.1"):
            before = previous + setting.encode() + b"\r\n"
            self.menu.write_bytes(before)
            with self.subTest(setting=setting), self.assertRaises(ValueError):
                MAIN(self.install)
            self.assertEqual(self.menu.read_bytes(), before)
            self.assertEqual(list(self.generations.iterdir()), [old])

    def test_readback_mismatch_leaves_no_published_generation(self):
        old = self.publish()
        original = self.menu.read_bytes()
        self.prepare("2.1")
        read = TOOL["read_file"]
        for target in (*NAMES, MARKER):
            def fail(parent, name, *args):
                data = read(parent, name, *args)
                return data[:-1] + b"!" if name == target else data
            with self.subTest(target=target), patch.dict(TOOL, read_file=fail):
                with self.assertRaises(ValueError):
                    MAIN(self.install)
                self.assertEqual(self.menu.read_bytes(), original)
                self.assertEqual(list(self.generations.iterdir()), [old])
        self.assertEqual(MAIN(self.install), 0)

    def test_write_or_sync_failure_and_interrupted_menu_rename(self):
        old = self.publish()
        original = self.menu.read_bytes()
        self.prepare("2.1")
        for operation in ("fsync", "rename", "sync", "replace"):
            with self.subTest(operation=operation), patch("os." + operation, side_effect=OSError("interrupted")):
                with self.assertRaisesRegex(OSError, "interrupted"):
                    MAIN(self.install)
                self.assertEqual(self.menu.read_bytes(), original)
                self.assertTrue(old.is_dir())
                self.assertEqual(list(self.menu.parent.iterdir()), [self.menu])
        self.assertTrue(self.generation.is_dir())
        self.assertEqual(MAIN(self.install), 0)
        self.assertEqual(installer_directory(self.menu.read_text()), f"EFI/installer/{self.generation.name}")
        self.assertTrue(old.is_dir())

    def test_failure_after_commit_keeps_both_and_retries_safely(self):
        old = self.publish()
        self.prepare("2.1")
        replace = os.replace

        def power_cut(*args, **kwargs):
            replace(*args, **kwargs)
            raise KeyboardInterrupt()

        with patch("os.replace", power_cut), self.assertRaises(KeyboardInterrupt):
            MAIN(self.install)
        self.assertEqual(MAIN(self.args), 0)
        self.assertTrue(old.is_dir())
        self.assertEqual(MAIN(self.install), 0)

    def test_post_sync_substitution_cannot_repoint_menu(self):
        old = self.publish()
        original = self.menu.read_bytes()
        self.prepare("2.1")
        self.sync.side_effect = lambda: (self.generation / "piano.dtb").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "piano.dtb"):
            MAIN(self.install)
        self.assertEqual(self.menu.read_bytes(), original)
        self.assertTrue(old.is_dir())

    def test_partial_staging_write_and_corrupt_menu_readback(self):
        old = self.publish()
        original = self.menu.read_bytes()
        self.prepare("2.1")
        write, read = TOOL["write_new"], TOOL["read_file"]

        def full(parent, name, data):
            if name == "piano.dtb":
                raise OSError("disk full")
            write(parent, name, data)

        def corrupt(parent, name, *args):
            return b"corrupt" if name.startswith(".menu-") else read(parent, name, *args)

        with patch.dict(TOOL, write_new=full), self.assertRaisesRegex(OSError, "disk full"):
            MAIN(self.install)
        self.assertEqual(list(self.generations.iterdir()), [old])
        with patch.dict(TOOL, read_file=corrupt), self.assertRaisesRegex(ValueError, "menu readback"):
            MAIN(self.install)
        self.assertEqual(self.menu.read_bytes(), original)
        self.assertEqual(list(self.menu.parent.iterdir()), [self.menu])

    def test_interruption_immediately_after_generation_rename(self):
        old = self.publish()
        original = self.menu.read_bytes()
        self.prepare("2.1")
        rename = os.rename

        def power_cut(*args, **kwargs):
            rename(*args, **kwargs)
            raise KeyboardInterrupt()

        with patch("os.rename", power_cut), self.assertRaises(KeyboardInterrupt):
            MAIN(self.install)
        self.assertEqual(self.menu.read_bytes(), original)
        self.assertTrue(self.generation.is_dir())
        self.assertEqual(MAIN(self.install), 0)
        self.assertTrue(old.is_dir())

    def test_concurrent_menu_edit_is_not_overwritten(self):
        self.prepare()
        edited = self.before.encode() + b"# concurrent edit\n"
        self.sync.side_effect = lambda: self.menu.write_bytes(edited)
        with self.assertRaisesRegex(ValueError, "changed while staging"):
            MAIN(self.install)
        self.assertEqual(self.menu.read_bytes(), edited)
        self.assertEqual(list(self.menu.parent.iterdir()), [self.menu])

    def test_default_writer_waits_between_publisher_recheck_and_replace(self):
        self.prepare()
        replace, flock = os.replace, fcntl.flock
        writer = threading.current_thread()
        attempted = threading.Event()
        blocked = threading.Event()
        jobs = []

        def observe_lock(fd, mode):
            if threading.current_thread() is not writer and mode == fcntl.LOCK_EX:
                try:
                    flock(fd, mode | fcntl.LOCK_NB)
                except BlockingIOError:
                    blocked.set()
                attempted.set()
            return flock(fd, mode)

        def change_default():
            try:
                return menu_cli(["default", str(self.menu), "macos"])
            finally:
                attempted.set()

        def race(src, dst, **kwargs):
            if dst == "unixnu.toml":
                jobs.append(pool.submit(change_default))
                self.assertTrue(attempted.wait(10))
            return replace(src, dst, **kwargs)

        with ThreadPoolExecutor(max_workers=1) as pool, patch("fcntl.flock", observe_lock), patch("os.replace", race):
            self.assertEqual(MAIN(self.install), 0)
            self.assertEqual(jobs[0].result(timeout=10), 0)
        self.assertTrue(blocked.is_set())
        expected = set_installer(self.before, f"EFI/installer/{self.generation.name}")
        self.assertEqual(self.menu.read_bytes(), expected.replace('default = "android"', 'default = "macos"').encode())

    def test_prune_only_after_matching_verified_efi_launch(self):
        old = self.publish("1.0")
        previous = self.publish("2.0")
        active = self.publish("2.1")
        self.assertEqual(MAIN(self.args), 0)
        for wrong in (dict(installed_os=b""), dict(cmdline=b"piano.installer=1\n"),
                      dict(kernel="1"*64), dict(dtb="2"*64)):
            with self.subTest(wrong=wrong), self.assertRaises(ValueError):
                self.launch(**wrong)
            self.assertTrue(old.is_dir() and previous.is_dir())
        original = self.menu.read_bytes()
        with self.assertRaises(ValueError):
            MAIN([*self.args[:2], previous.name.rsplit("-", 1)[-1], "--confirm"])
        self.assertTrue(previous.is_dir())
        self.assertEqual(self.launch(), 0)
        self.assertEqual(list(self.generations.iterdir()), [active])
        self.assertEqual(self.menu.read_bytes(), original)
        self.assertEqual(self.launch(), 0)

    def test_retry_after_second_unlink_keeps_unowned_partial_tree(self):
        incomplete = self.publish("1.0")
        (incomplete / "Image").unlink()
        old = self.publish("1.1")
        active = self.publish("2.0")
        pending = self.efi / "DARWIN/setup/pending-installer.json"
        pending.parent.mkdir()
        pending.write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "still pending"):
            self.launch()
        self.assertTrue((old / "Image").is_file())
        pending.unlink()
        unlink = os.unlink
        removed = []

        def fail_second(part, **kwargs):
            if len(removed) == 1:
                raise OSError("second unlink")
            unlink(part, **kwargs)
            removed.append(part)

        with patch("os.unlink", fail_second), self.assertRaisesRegex(OSError, "second unlink"):
            self.launch()
        retired = old.with_name(".prune-" + old.name)
        self.assertEqual(removed, ["Image"])
        self.assertEqual(set(os.listdir(retired)), set(os.listdir(incomplete)))
        self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), {active, incomplete})

    @contextmanager
    def fat_aliases(self, keep):
        # Model FAT's two names for one inode. Lookups use the actual
        # descriptor, directory listing still reports only the long name.
        names = {"efi": "EFI", "instal~1": "installer", "rollback": "installer", "1~1.0-2": keep.name}

        def alias(lookup):
            def lookup_short(path, *args, **kwargs):
                return lookup(names.get(str(path).casefold(), path), *args, **kwargs)
            return lookup_short

        with patch("os.open", alias(os.open)), patch("os.stat", alias(os.stat)):
            yield

    def test_short_name_and_long_name_resolve_to_the_same_directory(self):
        keep = self.publish("1.0")
        obsolete = self.publish("1.1")
        active = self.publish("2.0")
        self.menu.write_bytes(self.menu.read_bytes() + (
            b"[[entry]]\nid = 'rescue'\npath = '\\EFI\\installer\\1~1.0-2\\Image'\n"
            b"args = 'dtb=/EFI/INSTAL~1/1~1.0-2/piano.dtb'\n"))
        with self.fat_aliases(keep):
            self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), {keep, active})
        self.assertTrue((keep / "Image").is_file())
        self.assertFalse(obsolete.exists())

    def test_dotted_short_name_preserves_all_four_rollback_files(self):
        for prefix in ("/EFI/./INSTAL~1/1~1.0-2", r"\eFi\.\.\iNstAL~1\\.\1~1.0-2",
                       ".././INSTAL~1/./1~1.0-2", "/EFI/ROLLBACK/1~1.0-2"):
            with self.subTest(prefix=prefix):
                self.menu.write_bytes(self.before.encode())
                keep = self.publish("1.0")
                original = {name: (keep / name).read_bytes() for name in NAMES}
                obsolete = self.publish("1.1")
                active = self.publish("2.0")
                rescue = "[[entry]]\nid = 'rescue'\ntype = 'linux'\n"
                for key, name in zip(("path", "initrd", "dtb", "args_file"), NAMES):
                    rescue += f"{key} = '{prefix}/{name}'\n"
                self.menu.write_bytes(self.menu.read_bytes() + rescue.encode())
                with self.fat_aliases(keep):
                    self.assertEqual(self.launch(), 0)
                self.assertEqual(set(self.generations.iterdir()), {keep, active})
                self.assertFalse(obsolete.exists())
                self.assertEqual({name: (keep / name).read_bytes() for name in NAMES}, original)

    def test_recovery_only_retires_older_unreferenced_releases_with_no_records(self):
        newer = self.publish("2.4.10")
        keep = self.publish("2.4.7")
        old = self.publish("2.4.8")
        active = self.publish("2.4.9")
        self.menu.write_bytes(self.menu.read_bytes() + (
            b"[[entry]]\nid = 'rescue'\npath = '/EFI/INSTAL~1/1~1.0-2/Image'\n"))
        setup = self.efi / "DARWIN/setup"
        setup.mkdir()
        with patch.object(Path, "is_file", return_value=False), self.assertRaisesRegex(ValueError, "handoff"):
            self.launch(action="--recover")
        with self.fat_aliases(keep), patch.object(Path, "is_file", return_value=True), \
                patch.object(Path, "is_dir", return_value=True):
            self.assertEqual(self.launch(action="--check-obsolete"), 0)
            for path in (setup / "confirmed-installer.json", setup / "pending-installer.json",
                         setup / "state.json", setup.parent / "UPDATE.TXN"):
                path.touch()
                with self.assertRaisesRegex(ValueError, "pending"):
                    self.launch(action="--recover")
                path.unlink()
            self.assertEqual(set(self.generations.iterdir()), {newer, keep, old, active})
            self.assertEqual(self.launch(action="--recover"), 0)
            self.assertEqual(self.launch(action="--check-obsolete"), 4)
        self.assertEqual(set(self.generations.iterdir()), {newer, keep, active})

    def test_linux_volume_excludes_only_its_own_file_operands(self):
        self.before = generate_unixnu_toml(("android", "linux", "macos"), default="android")
        (self.menu.parent / "Ext4Dxe.efi").touch()
        self.menu.write_text(self.before)
        old = self.publish("2.4.7")
        active = self.publish("2.4.9")
        original = self.menu.read_text()
        linux = "\n[[entry]]\nid='extra'\ntype='linux'\nvolume='linux_rootfs'\n"
        for operand in ("", "path=''", "path=42", "path='relative/Image'", "path='/../../oops'",
                        "path='/'", "path='/boot/*'", "path='/boot//Image'", "path='/boot/./Image'", "path='/boot/'",
                        r"path='\boot\..\Image'", "path='/boot/Image'\ninitrd=42",
                        "path='/boot/Image'\ndtb='relative'", "path='/boot/Image'\nargs_file=''"):
            with self.subTest(operand=operand):
                self.menu.write_text(original + linux + operand + "\n")
                self.assertEqual(self.launch(), 3)
                self.assertEqual(set(self.generations.iterdir()), {old, active})
        for replacement in ('', 'volume = "macos_esp"', 'volume = "unknown"',
                            'volume = "linux_rootfs"\nargs = "initrd=/EFI/missing"'):
            self.menu.write_text(original.replace('volume = "linux_rootfs"', replacement))
            self.assertEqual(self.launch(), 3)
            self.assertTrue(old.is_dir())
        self.menu.write_text(original)
        with patch.dict(TOOL, referenced_directories=unittest.mock.Mock(side_effect=OSError("I/O failure"))), \
                patch("builtins.print") as report:
            self.assertEqual(self.launch(), 3)
            self.assertIn("I/O failure", report.call_args.args[0])
            self.assertIn("reclaimed 0 bytes", report.call_args.args[0])
        self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), {active})

    def test_dotted_missing_or_unsafe_path_vetoes_entire_prune(self):
        old = self.publish("1.0")
        unused = self.publish("1.1")
        active = self.publish("2.0")
        before = self.menu.read_bytes()
        (self.efi / "linked").symlink_to(self.generations)
        (self.efi / "link.bin").symlink_to(self.efi / "DARWIN/BOOT.BIN")
        # Success would discard confirmed-installer.json despite doing no cleanup.
        for path in ("/EFI/./INSTAL~1/MISSING/Image", "/EFI/./INSTAL~1/MISSING",
                     "/EFI/./UNKNOWN/rollback/Image", "missing/../file", "/EFI/DARWIN/missing",
                     "/EFI/linked/1~1.0-2/Image", "/EFI/link.bin", "/../EFI/DARWIN/BOOT.BIN",
                     "../../../EFI/DARWIN/BOOT.BIN"):
            with self.subTest(path=path):
                rescue = f"[[entry]]\nid='custom'\npath='/EFI/./INSTAL~1/1~1.0-2/Image'\ndtb='{path}'\n"
                self.menu.write_bytes(before + rescue.encode())
                with self.fat_aliases(old):
                    self.assertEqual(self.launch(), 3)
                self.assertEqual(set(self.generations.iterdir()), {old, unused, active})
                self.assertTrue(all((folder / name).is_file() for folder in (old, unused) for name in NAMES))

    def test_unresolvable_reference_prevents_all_pruning(self):
        old = self.publish("1.0")
        active = self.publish("2.0")
        original = self.menu.read_bytes()
        (self.generations / "linked").symlink_to(old)
        (self.generations / "file").write_bytes(b"keep")
        for alias in ("1~1.0-2", "linked", "file", ".."):
            ref = f'[[entry]]\nid = "custom"\nargs = "initrd=/EFI/installer/{alias}/initramfs.img"\n'
            self.menu.write_bytes(original + ref.encode())
            with self.subTest(alias=alias):
                self.assertEqual(self.launch(), 3)
                self.assertTrue((old / "Image").is_file() and active.is_dir())

    def test_acpi_missing_bare_filename_blocks_all_pruning(self):
        generations = {self.publish(v) for v in ("1.0", "1.1", "2.0")}
        (self.esp / "MISSING.aml").write_bytes(b"wrong directory")
        self.menu.write_bytes(self.menu.read_bytes() + b'[acpi]\nadd = ["MISSING.aml"]\n')
        self.assertEqual(self.launch(), 3)
        self.assertEqual(set(self.generations.iterdir()), generations)

    def test_acpi_spaced_filename_is_one_path(self):
        self.publish("1.0")
        active = self.publish("2.0")
        (self.menu.parent / "SSDT USB.aml").write_bytes(b"table")
        self.menu.write_bytes(self.menu.read_bytes() + b'[acpi]\nadd = ["./SSDT USB.aml"]\n')
        self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), {active})

    def test_acpi_array_checks_all_files_and_pins_fat_aliases(self):
        keep = self.publish("1.0")
        unused = self.publish("1.1")
        active = self.publish("2.0")
        (self.menu.parent / "DSDT.aml").write_bytes(b"first")
        self.menu.write_bytes(self.menu.read_bytes() + (
            b"[acpi]\nadd = [\n  'DSDT.aml', '.././INSTAL~1/1~1.0-2/Image',\n"
            b'  "SSDT\\u0020USB.aml", # last table\n]\n'))
        with self.fat_aliases(keep):
            self.assertEqual(self.launch(), 3)
            self.assertEqual(set(self.generations.iterdir()), {keep, unused, active})
            (self.menu.parent / "SSDT USB.aml").write_bytes(b"last")
            self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), {keep, active})

    def test_config_file_fields_keep_bare_names_and_spaces(self):
        old = self.publish("1.0")
        active = self.publish("2.0")
        self.menu.write_bytes(self.menu.read_bytes() + (
            b"[kits]\ndirectory = './Local Kits'\n[[kit]]\npath = 'Board Kit'\n"
            b"[[driver]]\npath = 'USB Driver.efi'\n[[dt_patch]]\nop = 'overlay'\nfile = './USB Overlay.dtbo'\n"
            b"[[entry]]\nid = 'rescue'\ntype = 'linux'\npath = './Linux Image'\ninitrd = 'RAM Disk'\n"
            b"dtb = 'board.dtb'\nargs_file = 'boot options'\n[entry.chosen]\nadd = ['not a file']\n"))
        (self.menu.parent / "Local Kits").mkdir()
        (self.menu.parent / "Board Kit").mkdir()
        for name in ("USB Driver.efi", "USB Overlay.dtbo", "Linux Image", "RAM Disk", "board.dtb"):
            (self.menu.parent / name).touch()
        self.assertEqual(self.launch(), 3)
        self.assertEqual(set(self.generations.iterdir()), {old, active})
        (self.menu.parent / "boot options").touch()
        self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), {active})

    def test_kext_file_fields_are_relative_to_the_bundle(self):
        old = self.publish("1.0")
        active = self.publish("2.0")
        self.menu.write_bytes(self.menu.read_bytes() + (
            b"[[entry]]\nid = 'xnu2'\ntype = 'xnu'\npath = '/EFI/DARWIN/BOOT.BIN'\n"
            b"[[entry.kext]]\nbundle = 'USB Support.kext'\nplist = 'USB Info.plist'\nexecutable = 'USB Driver'\n"
            b"[[entry.kext]]\nbundle = 'Config.kext'\nexecutable = ''\n"))
        bundle = self.menu.parent / "USB Support.kext"
        bundle.mkdir()
        (bundle / "USB Info.plist").touch()
        contents = self.menu.parent / "Config.kext/Contents"
        contents.mkdir(parents=True)
        (self.menu.parent / "USB Driver").touch()
        self.assertEqual(self.launch(), 3)
        self.assertEqual(set(self.generations.iterdir()), {old, active})
        (bundle / "USB Driver").touch()
        self.assertEqual(self.launch(), 3)
        self.assertEqual(set(self.generations.iterdir()), {old, active})
        (contents / "Info.plist").touch()
        self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), {active})

    def test_old_user_modified_referenced_and_unowned_trees_survive(self):
        extra = self.publish("1.0")
        (extra / "keep.txt").write_text("personal")
        modified = self.publish("1.1")
        (modified / "Image").write_text("mine")
        referenced = self.publish("1.2")
        self.menu.write_bytes(self.menu.read_bytes() + (
            f'[[entry]]\nid = "other"\npath = "/EFI/INSTALLER/{referenced.name}/Image"\n').encode())
        no_marker = self.publish("1.3")
        (no_marker / MARKER).unlink()
        bad_marker = self.publish("1.4")
        (bad_marker / MARKER).write_text("{}")
        outside = self.efi / "my-tools"
        outside.mkdir()
        (outside / "Image").write_bytes(b"keep")
        link = self.generations / ("9-" + "a"*64)
        link.symlink_to(outside)
        nested = self.publish("1.5")
        (nested / "Image").unlink()
        (nested / "Image").symlink_to(outside / "Image")
        obsolete = self.publish("1.6")
        active = self.publish("2.0")
        before = set(self.generations.iterdir()) - {obsolete}
        self.assertEqual(self.launch(), 0)
        self.assertEqual(set(self.generations.iterdir()), before)
        self.assertEqual((outside / "Image").read_bytes(), b"keep")
        self.assertTrue(link.is_symlink() and (nested / "Image").is_symlink())
        self.assertTrue(active.is_dir())

    def test_missing_or_damaged_active_files_block_confirmation_and_reuse(self):
        old = self.publish()
        active = self.publish("2.1")
        for part in (*NAMES, MARKER):
            file = active / part
            data = file.read_bytes()
            file.unlink()
            for state in ("missing", "corrupt", "symlink"):
                with self.subTest(part=part, state=state):
                    if state == "corrupt":
                        file.write_bytes(bytes(len(data)))
                    elif state == "symlink":
                        file.unlink()
                        copy = self.root / part
                        copy.write_bytes(data)
                        file.symlink_to(copy)
                    with self.assertRaises((ValueError, OSError)):
                        self.launch()
                    with self.assertRaises((ValueError, OSError)):
                        MAIN(self.install)
                    self.assertTrue(old.is_dir())
            file.unlink()
            file.write_bytes(data)
        self.assertEqual(MAIN(self.args), 0)

    def test_reject_unsafe_versions_metadata_and_paths(self):
        for version in ("../outside", "/tmp/out", r"..\out", "1.0/../x", "", "v1.", "v1\0", "a"*256):
            with self.subTest(version=version):
                doc = self.prepare()
                doc["version"] = version
                self.pin(doc)
                with self.assertRaises(ValueError):
                    MAIN(self.install)
        doc = self.prepare()
        doc["board"] = "other"
        self.pin(doc)
        with self.assertRaises(ValueError):
            MAIN(self.install)
        doc = self.prepare()
        doc["files"]["../Image"] = doc["files"].pop("Image")
        self.pin(doc)
        with self.assertRaises(ValueError):
            MAIN(self.install)
        self.prepare()
        with self.assertRaises(ValueError):
            MAIN([str(self.esp / "../esp"), *self.install[1:]])
        self.menu.write_bytes(set_installer(self.before, "EFI/installer/1-deadbeef")
                              .replace("/1-deadbeef/", "/../unsafe/").encode())
        with self.assertRaises(ValueError):
            MAIN(self.install)
        self.assertFalse(self.generations.exists())

    def test_no_symlink_components_or_foreign_destination(self):
        self.prepare()
        self.generations.mkdir()
        self.generation.mkdir()
        for i, path in enumerate((self.esp, self.efi, self.menu.parent, self.menu, self.generations,
                                  self.generation, self.image, self.metadata)):
            with self.subTest(path=path):
                real = self.root / f"real{i}"
                path.rename(real)
                path.symlink_to(real)
                with self.assertRaises((OSError, ValueError)):
                    MAIN(self.install)
                self.assertTrue(path.is_symlink())
                path.unlink()
                real.rename(path)
        with self.assertRaises((ValueError, OSError)):
            MAIN(self.install)
        self.assertEqual(list(self.generation.iterdir()), [])
        self.assertEqual(self.menu.read_bytes(), self.before.encode())

    def test_incomplete_temporary_tree_cannot_be_mistaken_for_installer(self):
        active = self.publish()
        tmp = self.generations / ".stage-interrupted"
        shutil.copytree(active, tmp)
        (tmp / "cmdline").unlink()
        self.assertEqual(self.launch(), 0)
        self.assertTrue((tmp / "Image").is_file())


if __name__ == "__main__":
    unittest.main()
