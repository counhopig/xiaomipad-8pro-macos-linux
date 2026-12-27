#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for boot/menu unixnu.toml generation and updates."""
from pathlib import Path
import sys
import tempfile
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO))

from boot.menu import (  # noqa: E402
    DEFAULT_FALLBACK_TIMEOUT,
    DEFAULT_MULTI_TIMEOUT,
    LAYOUTS,
    LinuxEntry,
    MacosEntry,
    generate_unixnu_toml,
    installer_directory,
    parse_unixnu_toml,
    set_default_system,
    set_installer,
)
from boot.menu.config import main as cli_main  # noqa: E402


class MenuConfigTests(unittest.TestCase):
    def test_single_os_hides_menu_by_default(self):
        text = generate_unixnu_toml(LAYOUTS["macos"])
        doc = tomllib.loads(text)
        self.assertEqual(doc["version"], 1)
        self.assertEqual(doc["boot"]["default"], "macos")
        self.assertEqual(doc["boot"]["timeout"], 0)
        self.assertEqual(doc["boot"]["fallback_timeout"], DEFAULT_FALLBACK_TIMEOUT)
        self.assertEqual(doc["ui"]["title"], "Xiaomi Pad 8 Pro")
        ids = [e["id"] for e in doc["entry"]]
        self.assertEqual(ids, ["macos", "reset", "shutdown", "fastboot"])
        mac = doc["entry"][0]
        self.assertEqual(mac["type"], "xnu")
        self.assertEqual(mac["path"], "/EFI/DARWIN/BOOT.BIN")

    def test_all_four_installer_layouts(self):
        expected = {
            "macos": (["macos", "reset", "shutdown", "fastboot"], 0, False),
            "android-macos": (["macos", "android", "reset", "shutdown", "fastboot"], DEFAULT_MULTI_TIMEOUT, False),
            "linux-macos": (["macos", "linux", "reset", "shutdown", "fastboot"], DEFAULT_MULTI_TIMEOUT, True),
            "android-linux-macos": (
                ["macos", "linux", "android", "reset", "shutdown", "fastboot"],
                DEFAULT_MULTI_TIMEOUT,
                True,
            ),
        }
        for layout_name, (want_ids, want_timeout, has_linux) in expected.items():
            text = generate_unixnu_toml(LAYOUTS[layout_name])
            doc = tomllib.loads(text)
            self.assertEqual([e["id"] for e in doc["entry"]], want_ids)
            self.assertEqual(doc["boot"]["timeout"], want_timeout)
            self.assertEqual(doc["boot"]["default"], "macos")
            if has_linux:
                self.assertEqual(doc["driver"], [{"path": "/EFI/UniXNU/Ext4Dxe.efi", "connect": True}])
                linux = next(e for e in doc["entry"] if e["id"] == "linux")
                self.assertEqual(linux["volume"], "linux_rootfs")
                self.assertEqual(linux["path"], "/boot/piano/vmlinuz")
                self.assertEqual(linux["initrd"], "/boot/piano/initrd.img")
                self.assertEqual(linux["dtb"], "/boot/piano/dtb")
                self.assertEqual(linux["args_file"], "/boot/piano/cmdline")
            else:
                self.assertNotIn("driver", doc)

    def test_multi_os_mac_style_zero_timeout_and_android_action(self):
        text = generate_unixnu_toml(
            ("android", "macos", "linux"),
            default="linux",
            timeout=0,
            linux=LinuxEntry(
                title="Ubuntu 24.04",
                path="/EFI/LINUX/Image",
                initrd="/EFI/LINUX/initrd.img",
                dtb="/EFI/LINUX/sm8750-xiaomi-piano.dtb",
                args="root=PARTLABEL=linux_rootfs rw quiet",
            ),
        )
        parsed = parse_unixnu_toml(text)
        self.assertEqual(parsed["systems"], ("macos", "linux", "android"))
        self.assertEqual(parsed["default"], "linux")
        self.assertEqual(parsed["timeout"], 0)
        by_id = {e["id"]: e for e in parsed["entries"]}
        self.assertEqual(by_id["android"], {
            "id": "android",
            "title": "Android",
            "type": "action",
            "action": "android",
        })
        self.assertEqual(by_id["linux"]["args"], "root=PARTLABEL=linux_rootfs rw quiet")
        self.assertEqual(by_id["linux"]["dtb"], "/EFI/LINUX/sm8750-xiaomi-piano.dtb")

    def test_set_default_preserves_comments_drivers_and_custom_fields(self):
        initial = (
            generate_unixnu_toml(
                LAYOUTS["android-linux-macos"],
                macos=MacosEntry(path="/EFI/DARWIN/BOOT.BIN", args="-v"),
                linux=LinuxEntry(args="console=tty0"),
            )
            + "# operator note preserved across default switches\n"
        )
        initial = initial.replace('default = "macos"', 'default = "macos" # initial default', 1)
        updated = set_default_system(initial, "android")
        self.assertIn("# operator note preserved across default switches\n", updated)
        self.assertIn('default = "android" # initial default', updated)
        parsed = parse_unixnu_toml(updated)
        self.assertEqual(parsed["default"], "android")
        self.assertEqual(parsed["timeout"], DEFAULT_MULTI_TIMEOUT)
        doc = tomllib.loads(updated)
        self.assertEqual(doc["driver"], [{"path": "/EFI/UniXNU/Ext4Dxe.efi", "connect": True}])
        by_id = {e["id"]: e for e in parsed["entries"]}
        self.assertEqual(by_id["macos"]["args"], "-v")
        self.assertEqual(by_id["linux"]["args"], "console=tty0")

        macos_only = generate_unixnu_toml(LAYOUTS["macos"])
        with self.assertRaises(ValueError):
            set_default_system(macos_only, "linux")
        with self.assertRaises(ValueError):
            set_default_system(macos_only, "fastboot")

    def test_installer_is_an_esp_loader_in_every_layout(self):
        directory = "EFI/installer/2.0.0-rc1-0123abcd"
        for systems in LAYOUTS.values():
            with self.subTest(systems=systems):
                original = generate_unixnu_toml(systems)
                self.assertIsNone(installer_directory(original))
                text = generate_unixnu_toml(systems, installer=directory)
                self.assertEqual(text, set_installer(original, directory))
                self.assertTrue(text.startswith(original))
                self.assertEqual(installer_directory(text), directory)
                self.assertEqual(set_installer(text, directory), text)
                parsed = parse_unixnu_toml(text)
                self.assertEqual(parsed["systems"], systems)
                self.assertEqual(parsed["entries"][-1], {
                    "id": "installer", "title": "Install and update", "type": "linux",
                    "path": f"/{directory}/Image", "initrd": f"/{directory}/initramfs.img",
                    "dtb": f"/{directory}/piano.dtb", "args_file": f"/{directory}/cmdline",
                })
                with self.assertRaises(ValueError):
                    set_default_system(text, "installer")

    def test_move_preserves_comments_quotes_crlf_and_custom_entries(self):
        old, new = "EFI/installer/2.0-0123abcd", "EFI/installer/2.1-deadbeef"
        text = generate_unixnu_toml(LAYOUTS["android-linux-macos"], default="android")
        text += f'  [[entry]] # custom\nid = "other"\npath = "/{old}/Image"\n'
        added = set_installer(text, old)[len(text):]
        added = added.replace("[[entry]]", "\t[[entry]]  # installer").replace('"', "'")
        added = added.replace("path =", "  path\t=").replace("/Image'", "/Image' # file")
        added += "# retain notes\n[entry.chosen]\ncustom = 'unchanged'\n"
        tail = "[[entry]]\nid = 'third'\ntype = 'action'\naction = 'reset'"
        def crlf(s):
            return s.replace("\n", "\r\n")

        before = crlf(text + added + tail)
        after = set_installer(before, new)
        self.assertEqual(after, crlf(text + added.replace(old, new) + tail))
        self.assertEqual(parse_unixnu_toml(after)["default"], "android")
        self.assertEqual(installer_directory(after), new)

    def test_reject_ambiguous_or_invalid_installer(self):
        old = "EFI/installer/2.0-0123abcd"
        plain = generate_unixnu_toml(("macos",))
        text = set_installer(plain, old)
        for broken in (
            text + text[len(plain):], text.replace("initrd =", "# initrd ="),
            text.replace('type = "linux"', 'type = "xnu"'),
            text + 'volume = "linux_rootfs"\n', text.replace(old, old + "/..", 1),
            text.replace("piano.dtb", "other.dtb"), text.replace(old, old + "a", 1),
            "version = 1\n[entry.installer]\npath = 'unrelated'\n",
        ):
            with self.subTest(broken=broken), self.assertRaises(ValueError):
                set_installer(broken, "EFI/installer/2.1-aabbccdd")
        for name in ("", "/" + old, old + "/", old + "/../other", old + "\\Image", "EFI/installer/../2.1-deadbeef",
                     "EFI/installer/v2-xyz", "EFI/installer/a..b-deadbeef", "EFI/installer/" + "a" * 256 + "-0123abcd"):
            with self.subTest(directory=name), self.assertRaises(ValueError):
                set_installer(plain, name)

    def test_installer_rejects_manual_hidden_and_spliced_entries(self):
        old = "EFI/installer/1-deadbeef"
        text = generate_unixnu_toml(("macos",), installer=old)
        for setting in ("confirm = true", 'confirm = "Continue?"', "enabled = false",
                        'args = "extra=1"', 'args = ""', 'confirm_args = ["debug"]',
                        'confirm_titles = ["Debug"]'):
            broken = text + setting + "\n"
            with self.subTest(setting=setting), self.assertRaises(ValueError):
                set_installer(broken, "EFI/installer/2-abcd1234")
            with self.assertRaises(ValueError):
                installer_directory(broken)
        for field in ('"installer"', '"/EFI/installer/1-deadbeef/Image"', '"Install and update"'):
            for value in (" " + field[1:-1], field[1:-1] + " "):
                with self.subTest(value=value), self.assertRaises(ValueError):
                    set_installer(text.replace(field, f'"{value}"'), old)
        self.assertEqual(installer_directory(text + "confirm = false\nenabled = true\n"), old)

    def test_fat_full_path_boundary(self):
        plain = generate_unixnu_toml(("macos",))
        longest = "EFI/installer/" + "v" * 163 + "-" + "a" * 64
        too_long = longest.replace("/v", "/vv")
        self.assertEqual(len("/" + longest + "/initramfs.img"), 257)
        self.assertEqual(len("/" + too_long + "/initramfs.img"), 258)
        text = set_installer(plain, longest)
        self.assertEqual(installer_directory(text), longest)
        # Escapes and redundant separators collapse before the FAT length check.
        self.assertEqual(installer_directory(text.replace("/EFI/", r"\\EFI//")), longest)
        with self.assertRaises(ValueError):
            set_installer(plain, too_long)
        with self.assertRaises(ValueError):
            installer_directory(text.replace(longest, too_long))

    def test_quoted_keys_and_escaped_values_preserve_unrelated_text(self):
        old, new = "EFI/installer/1-deadbeef", "EFI/installer/2-1234abcd"
        text = generate_unixnu_toml(("macos", "android"), installer=old)
        text = text.replace("[boot]", r'["b\u006fot"]').replace("default =", "'default' =")
        text = text.replace("[[entry]]", r'[[ "e\u006etry" ]]')
        text = text.replace('id = "installer"', r'"i\u0064" = "inst\u0061ller"')
        text = text.replace("path =", r'"pa\u0074h" =').replace("args_file =", "'args_file'\t=")
        text = text.replace("initrd =", '"initrd" =').replace("dtb =", "'dtb' =")
        text += '# path = """ignored""" and x = 1.5\n[entry.chosen]\nnote = \'# "path" = 9.0\'\n'
        text += 'meta = [{ "k" = "v" },\n# next\n[1, 2, 0xff, 0b10, 0o7, 1_024, true],]\n'
        text = "\ufeff" + text.replace("\n", "\r\n")
        before = text.replace(old, r"EFI/inst\u0061ller/1-deadbeef")
        before = before.replace("/Image\"", r'/Im\u0061ge"')
        self.assertEqual(installer_directory(before), old)
        updated = set_installer(before, new)
        self.assertEqual(updated, text.replace(old, new))
        self.assertEqual(set_default_system(updated, "android"),
                         updated.replace("'default' = \"macos\"", "'default' = \"android\""))

    def test_unsupported_firmware_toml_is_rejected_before_edit(self):
        old = "EFI/installer/1-deadbeef"
        text = generate_unixnu_toml(("macos", "android"), installer=old)
        for bad in ('"""\nfoo\n"""', "'''one line'''", "1.25", "[{x = 1e3}]", "nan", "1970-01-01",
                    "12:34:56", r'"x\b"', r'"x\f"', r'"x\u0000tail"'):
            broken = text + f"custom = {bad}\n"
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                set_installer(broken, old)
            with self.assertRaises(ValueError):
                set_default_system(broken, "android")

    def test_default_preserves_line_endings_and_final_newline(self):
        text = generate_unixnu_toml(("macos", "android"), default="android")
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "unixnu.toml"
            for linebreak in ("\r\n", "\n"):
                before = text.replace("\n", linebreak).rstrip().encode()
                cfg.write_bytes(before)
                self.assertEqual(cli_main(["default", str(cfg), "macos"]), 0)
                self.assertEqual(cfg.read_bytes(), before.replace(b'default = "android"', b'default = "macos"'))

    def test_validation_errors(self):
        with self.assertRaises(ValueError):
            generate_unixnu_toml(())
        with self.assertRaises(ValueError):
            generate_unixnu_toml(("windows",))
        with self.assertRaises(ValueError):
            generate_unixnu_toml(("macos", "macos"))
        with self.assertRaises(ValueError):
            generate_unixnu_toml(("macos",), default="android")
        with self.assertRaises(ValueError):
            generate_unixnu_toml(("macos",), macos=MacosEntry(path="relative/BOOT.BIN"))
        with self.assertRaises(ValueError):
            generate_unixnu_toml(("linux",), linux=LinuxEntry(dtb="firmware"))
        with self.assertRaises(ValueError):
            generate_unixnu_toml(("macos",), timeout=-2)
        with self.assertRaises(ValueError):
            generate_unixnu_toml(("macos",), fallback_timeout=0)

        custom_fb = parse_unixnu_toml(generate_unixnu_toml(("macos",), fallback_timeout=20))
        self.assertEqual(custom_fb["fallback_timeout"], 20)

    def test_cli_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "unixnu.toml"
            self.assertEqual(cli_main(["generate", "--layout", "android-macos", "-o", str(cfg)]), 0)
            self.assertEqual(parse_unixnu_toml(cfg.read_text())["default"], "macos")
            self.assertEqual(cli_main(["default", str(cfg), "android"]), 0)
            self.assertEqual(parse_unixnu_toml(cfg.read_text())["default"], "android")

    def test_write_atomic_unlinks_temp_on_error(self):
        from unittest import mock

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cfg = root / "unixnu.toml"
            self.assertEqual(cli_main(["generate", "--layout", "android-macos", "-o", str(cfg)]), 0)
            original = cfg.read_text(encoding="utf-8")

            with mock.patch.object(Path, "replace", side_effect=OSError("rename failed")):
                with self.assertRaisesRegex(OSError, "rename failed"):
                    cli_main(["default", str(cfg), "android"])
            self.assertEqual(cfg.read_text(encoding="utf-8"), original)
            self.assertEqual(sorted(p.name for p in root.iterdir()), ["unixnu.toml"])

            real_ntf = tempfile.NamedTemporaryFile

            class FailingWriter:
                def __init__(self, inner):
                    self._inner = inner
                    self.name = inner.name

                def __enter__(self):
                    self._inner.__enter__()
                    return self

                def __exit__(self, *args):
                    return self._inner.__exit__(*args)

                def write(self, _data):
                    raise OSError("disk full")

            with mock.patch.object(tempfile, "NamedTemporaryFile", side_effect=lambda *a, **kw: FailingWriter(real_ntf(*a, **kw))):
                with self.assertRaisesRegex(OSError, "disk full"):
                    cli_main(["default", str(cfg), "android"])
            self.assertEqual(cfg.read_text(encoding="utf-8"), original)
            self.assertEqual(sorted(p.name for p in root.iterdir()), ["unixnu.toml"])


if __name__ == "__main__":
    unittest.main()
