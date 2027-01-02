#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host unit tests for tools/boot-switch (config.py delegation, lsblk ESP gate, request write/readback and clear-attempts)."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "boot/menu"))
import config as menu_config  # noqa: E402

BOARD_STAGE0 = tomllib.loads((REPO / "boards/piano/board.toml").read_text(encoding="utf-8"))["boot"]["stage0"]
SDAM_OFFSET = int(BOARD_STAGE0["sdam_offset"])
SDAM_STAGE_OFFSET = int(BOARD_STAGE0["sdam_stage_offset"])
SDAM_OF_SUFFIX = BOARD_STAGE0["sdam_of_suffix"]
SDAM_HEADER_OFFSET = int(BOARD_STAGE0["sdam_header_offset"])
SDAM_HEADER_VALUE = int(BOARD_STAGE0["sdam_header_value"])

MAILBOX_HELPER_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "handoff.h"

#define SDAM_FIXTURE_BYTES 128u

static int buf_read8(void *ctx, stage0_u8 reg, stage0_u8 *val)
{
    const stage0_u8 *buf = (const stage0_u8 *)ctx;
    if (reg >= SDAM_FIXTURE_BYTES) return -1;
    *val = buf[reg];
    return 0;
}

static int buf_write8(void *ctx, stage0_u8 reg, stage0_u8 val)
{
    stage0_u8 *buf = (stage0_u8 *)ctx;
    if (reg < STAGE0_SDAM_MIN_OFFSET || reg >= SDAM_FIXTURE_BYTES) return -1;
    buf[reg] = val;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "seed-guard") == 0) {
        FILE *fp = fopen(argv[2], "r+b");
        if (!fp) return 2;
        stage0_u8 buf[SDAM_FIXTURE_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        struct stage0_sdam_io io = { buf_read8, buf_write8, buf, SDAM_BASE };
        struct stage0_guard g = { 1u, 1u, 2u, 3u };
        if (stage0_sdam_guard_write(&io, &g) != 0) { fclose(fp); return 2; }
        fseek(fp, 0, SEEK_SET);
        fwrite(buf, 1, sizeof(buf), fp);
        fclose(fp);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "read") == 0) {
        FILE *fp = fopen(argv[2], "rb");
        if (!fp) return 2;
        stage0_u8 buf[SDAM_FIXTURE_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        fclose(fp);
        struct stage0_sdam_io io = { buf_read8, buf_write8, buf, SDAM_BASE };
        unsigned req = 0;
        int has_req = stage0_sdam_request_read(&io, &req);
        struct stage0_guard g;
        int has_guard = stage0_sdam_guard_read(&io, &g);
        if (has_guard < 0) return 2;
        printf("req=%d:%u guard=%d:%u/%u/%u/%u\n",
               has_req, req, has_guard, g.launcher, g.boot_bin, g.macos, g.linux_os);
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "write-stage") == 0) {
        unsigned val = (unsigned)strtoul(argv[3], NULL, 0);
        FILE *fp = fopen(argv[2], "r+b");
        if (!fp) return 2;
        stage0_u8 buf[SDAM_FIXTURE_BYTES];
        if (fread(buf, 1, sizeof(buf), fp) != sizeof(buf)) { fclose(fp); return 2; }
        struct stage0_sdam_io io = { buf_read8, buf_write8, buf, SDAM_BASE };
        if (stage0_sdam_stage_write(&io, SDAM_STAGE_BASE, (stage0_u8)val) != 0) { fclose(fp); return 1; }
        fseek(fp, 0, SEEK_SET);
        fwrite(buf, 1, sizeof(buf), fp);
        fclose(fp);
        return 0;
    }
    return 2;
}
"""


class BootSwitchTests(unittest.TestCase):
    def test_ota_guard_kernel_read(self):
        # Replay the guard registration without downloading XNU. sysctl_root
        # returns EPERM to kernel_sysctlbyname for OIDs without CTLFLAG_KERN.
        root = REPO / "kernel/patches/xnu-12377.121.6"
        source = self.work / "bsd/dev/arm64/sysctl.c"
        source.parent.mkdir(parents=True)
        for name in (root / "series").read_text().splitlines():
            if not name.endswith(".patch"):
                continue
            patch = root / name
            if name.startswith("sm8750/k27/0063-"):
                hunk = patch.read_text().split("+++ b/bsd/dev/arm64/sysctl.c\n")[1].split("diff --git")[0]
                source.write_text("".join(line[1:] for line in hunk.splitlines(True) if line.startswith("+")))
            elif name == "local/arm64-read-boot-guard-in-kernel.patch":
                subprocess.run(["git", "apply", "--include=bsd/dev/arm64/sysctl.c", patch],
                               cwd=self.work, check=True)
        kind = source.read_text().split("SYSCTL_PROC(_machdep, OID_AUTO, piano_boot_guard,")[1].split(",")[0]
        self.assertEqual({flag.strip() for flag in kind.split("|")},
                         {"CTLTYPE_STRING", "CTLFLAG_RD", "CTLFLAG_LOCKED", "CTLFLAG_KERN"})

    def build_darwin(self):
        # Compile the Darwin command path on Linux. Writes require explicit test opt-in.
        for name in ('CoreFoundation/CoreFoundation.h', 'IOKit/IOKitLib.h'):
            header = self.work / name
            header.parent.mkdir(exist_ok=True)
            header.write_text('')
        (self.work / 'sys').mkdir(exist_ok=True)
        (self.work / 'sys/reboot.h').write_text('#define RB_AUTOBOOT 0\n#define reboot mock_reboot\n')
        stub = self.work / 'darwin.c'
        stub.write_text(r"""
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#define sync() ((void)0)
#define execv(path, args) mock_shutdown(path, args)
static int mock_shutdown(const char *path, char *const args[]) {
    if (!getenv("TEST_WRITE") || strcmp(path, "/sbin/shutdown") ||
        strcmp(args[1], "-r") || strcmp(args[2], "now")) abort();
    _exit(getenv("FAIL_REBOOT") != NULL);
}
static int mock_reboot(int flags) {
    if (flags || !getenv("TEST_WRITE")) abort();
    puts("reboot");
    errno = EPERM;
    return getenv("FAIL_REBOOT") ? -1 : 0;
}
typedef const void *CFTypeRef, *CFStringRef, *CFDictionaryRef, *CFMutableDictionaryRef, *CFNumberRef;
typedef int io_service_t, kern_return_t;
enum { kIOMainPortDefault, kIOReturnNotPrivileged, kCFNumberIntType };
#define KERN_SUCCESS 0
#define CFSTR(s) (s)
#define kCFAllocatorDefault NULL
#define kCFStringEncodingUTF8 0
static int yes, no, dict, number, zero;
typedef const void *CFDataRef;
static unsigned char raw[128], prev[49];
#define CFDataGetTypeID() 4
static const unsigned char *CFDataGetBytePtr(CFDataRef d) {
    if (d != raw && d != prev) abort();
    return d;
}
#define CFDataGetLength(d) (strlen(getenv((d) == prev ? "PREV_RAW" : "RAW")) / 2)
#define kCFBooleanTrue (&yes)
#define kCFBooleanFalse (&no)
#define CFRelease(p) ((void)(p))
#define IOObjectRelease(p) ((void)(p))
#define IOServiceMatching(name) (name)
#define IOServiceGetMatchingService(port, name) (!strcmp(name, "PianoBootMailbox") && !getenv("NO_SERVICE"))
#define CFStringCreateWithCString(a, s, enc) (s)
#define CFDictionaryCreateMutable(...) (&dict)
#define CFStringGetTypeID() 5
#define CFEqual(a, b) (!strcmp(a, b))
static const char *written, *pending;
static void CFDictionarySetValue(CFMutableDictionaryRef d, CFStringRef k, CFTypeRef v) {
    if (d != &dict || !getenv("TEST_WRITE") || strcmp(k, "request-next")) abort();
    written = v;
}
static int IORegistryEntrySetCFProperties(int service, CFDictionaryRef d) {
    if (!service || d != &dict || !written) abort();
    printf("request-next=%s\n", written);
    if (getenv("FAIL_WRITE") && !strcmp(written, getenv("FAIL_WRITE"))) return kIOReturnNotPrivileged;
    pending = getenv("REPLACEMENT") ? getenv("REPLACEMENT") : written;
    return KERN_SUCCESS;
}
#define CFDictionaryGetTypeID() 1
#define CFNumberGetTypeID() 2
#define CFNumberIsFloatType(n) 0
#define CFNumberGetValue(n, type, out) (*(out) = *(const int *)(n), 1)
static int CFGetTypeID(CFTypeRef v) {
    if (!v) abort();
    if (v == pending) return CFStringGetTypeID();
    if (v == raw || v == prev) return 4;
    return v == &dict ? 1 : v == &number || v == &zero ? 2 : 3;
}
static int IORegistryEntryCreateCFProperties(int s, CFMutableDictionaryRef *d, void *a, int flags) {
    (void)s; (void)a; (void)flags;
    *d = &dict;
    number = getenv("COUNT") ? atoi(getenv("COUNT")) : 0;
    return getenv("ERROR") != NULL;
}
static CFTypeRef CFDictionaryGetValue(CFDictionaryRef d, CFStringRef key) {
    (void)d;
    if (getenv("MISSING") && !strcmp(key, getenv("MISSING"))) return NULL;
    int is_prev = !strcmp(key, "prev_boot_evidence");
    if (is_prev || !strcmp(key, "boot_evidence")) {
        unsigned char *data = is_prev ? prev : raw;
        const char *hex = getenv(is_prev ? "PREV_RAW" : "RAW");
        if (!hex) return NULL;
        if (getenv(is_prev ? "PREV_WRONG" : "WRONG")) return &zero;
        if (strlen(hex)/2 > (is_prev ? sizeof(prev) : sizeof(raw))) abort();
        for (size_t i = 0; i < strlen(hex)/2; ++i)
            if (sscanf(hex + 2*i, "%2hhx", data + i) != 1) abort();
        return data;
    }
    if (!strcmp(key, "have-android")) return &no;
    if (!strcmp(key, "have-fastboot")) return &yes;
    if (!strcmp(key, "pending-next")) {
        if (!written) pending = getenv("INITIAL_PENDING");
        return getenv("BAD_PENDING") ? (CFTypeRef)&zero : pending;
    }
    if (!strcmp(key, "ota-status")) return &dict;
    if (!strcmp(key, "guard_healthy")) return getenv("BAD_TYPE") ? &zero : &yes;
    if (!strcmp(key, "bundle_attempts") || !strcmp(key, "attempts")) return &number;
    if (!strcmp(key, "macos_attempts") || !strcmp(key, "selector")) return &zero;
    if (!strcmp(key, "prev_latched") && number >= 2) return &yes;
    return &no;
}
#include "boot-switch.c"
""")
        exe = self.work / 'darwin'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-D_GNU_SOURCE', '-D__APPLE__',
                        '-U__linux__', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', '-I', self.work, '-I', REPO / 'tools/boot-switch',
                        stub, '-o', exe], check=True)

        return exe

    def test_macos_next(self):
        exe = self.build_darwin()

        def check(target, status, events, *args, **env):
            result = subprocess.run([exe, 'next', target, *args], capture_output=True, text=True,
                                    env=dict(os.environ, TEST_WRITE='1', **env))
            self.assertEqual(result.returncode, status, result.stderr)
            self.assertEqual(result.stdout.splitlines(), events)
            return result.stderr

        mark = 'request-next=fastboot'
        restart = [mark, 'reboot']
        rollback = [*restart, 'request-next=none']
        self.assertIn('fastboot', subprocess.check_output([exe, '--help'], text=True))
        check('fastboot', 0, restart)
        check('Fastboot', 0, [mark], '--no-reboot', INITIAL_PENDING='android')
        check('fastboot', 1, [mark], FAIL_WRITE='fastboot')
        check('fastboot', 1, [mark], '--no-reboot', FAIL_WRITE='fastboot')
        check('fastboot', 1, rollback, FAIL_REBOOT='1')
        self.assertIn('rollback failed', check('fastboot', 1, rollback, FAIL_REBOOT='1', FAIL_WRITE='none'))
        check('fastboot', 1, restart, FAIL_REBOOT='1', INITIAL_PENDING='fastboot')
        check('fastboot', 1, restart, FAIL_REBOOT='1', REPLACEMENT='menu')
        for env in (dict(NO_SERVICE='1'), dict(ERROR='1'), dict(MISSING='have-fastboot'),
                    dict(BAD_PENDING='1'), dict(INITIAL_PENDING='android')):
            check('fastboot', 1, [], **env)
        for target in ('macos', 'linux', 'android', 'menu', 'ubuntu'):
            canonical = 'linux' if target == 'ubuntu' else target
            check(target, 0, ['request-next=' + canonical], '--no-reboot')
        check('android', 1, ['request-next=android', 'request-next=none'], FAIL_REBOOT='1')
        check('unknown', 2, [], '--no-reboot')
        check('fastboot', 2, [], '--invalid')
        self.assertEqual(self.run_switch('next', 'fastboot', '--no-reboot', check=False).returncode, 2)

    def test_macos_reboot_failure_closed_stderr(self):
        exe = self.build_darwin()
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, 'wb') as stderr:
            result = subprocess.run([exe, 'next', 'fastboot'], stderr=stderr,
                                    stdout=subprocess.PIPE, text=True,
                                    env=dict(os.environ, TEST_WRITE='1', FAIL_REBOOT='1'))
        self.assertEqual(result.stdout.splitlines(),
                         ['request-next=fastboot', 'reboot', 'request-next=none'])
        self.assertEqual(result.returncode, 1)

    def test_macos_ota_status(self):
        exe = self.build_darwin()

        def run(*extra, **env):
            return subprocess.run([exe, '--ota-status', *extra], env={**os.environ, **env},
                                  capture_output=True)

        raw = bytes([1, 2, 3, 0, 7, 0, 0, 0]) + (2**32 + 13).to_bytes(8, 'little') + bytes(range(80))
        expected = dict(boot_source='prev', prev_probe='compatible', next_event=None,
                        loaded_bytes=2**32 + 13, loaded_sha256=raw[32:64].hex(),
                        esp_partition_uuid=raw[16:32].hex(), esp_root_code_sha256=raw[64:].hex())
        empty = dict.fromkeys(expected)
        invalid = [raw[:-1], raw + b'x', bytes(96)]
        for offset, value in ((0, 2), (1, 6), (2, 4), (3, 1), (4, 8), (7, 128), (4, 6), (4, 5), (4, 3)):
            invalid.append(raw[:offset] + bytes([value]) + raw[offset+1:])
        for data, fields in [(raw, expected), *((v, empty) for v in invalid)]:
            state = json.loads(run(RAW=data.hex()).stdout)
            self.assertFalse(state['prev_latched'])
            self.assertEqual(state['attempts'], 0)
            self.assertEqual({k: state[k] for k in fields}, fields)
            self.assertEqual(state['write_provider'], 'unsupported')
        wrong = json.loads(run(RAW=raw.hex(), WRONG='1').stdout)
        self.assertEqual({k: wrong[k] for k in empty}, empty)
        base = ('{"guard_healthy":true,"attempts":0,"macos_attempts":0,"bundle_attempts":0,'
                '"prev_latched":false,"active_bundle":null,"trial":false,"trial_acked":false,'
                '"selector":0,"fastboot":false,"write_provider":"unsupported"')
        boot = (',"boot_source":"prev","loaded_bytes":4294967309,"loaded_sha256":"' + raw[32:64].hex()
                + '","esp_partition_uuid":"' + raw[16:32].hex() + '","esp_root_code_sha256":"'
                + raw[64:].hex() + '","prev_probe":"compatible","next_event":null')

        def check_prev(record=None, fields=None, **extra):
            if record is not None:
                extra['PREV_RAW'] = record.hex()
            fragment = ',' + json.dumps(fields, separators=(',', ':'))[1:-1] if fields else ''
            for env, suffix in (({}, ''), (dict(RAW=raw.hex()), boot)):
                with self.subTest(record=record, boot=bool(env), wrong='PREV_WRONG' in extra):
                    result = run(**env, **extra)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout, (base + fragment + suffix + '}\n').encode())

        check_prev()
        digest = bytes(range(224, 256))
        streamed = struct.pack('<BBB5xQ', 1, 3, 1, 1 << 56) + digest
        check_prev(streamed, dict(prev_bytes=1 << 56, prev_sha256=digest.hex(), prev_reused_loaded=False))
        reused = struct.pack('<BBB5xQ', 1, 0, 3, 2**64 - 1) + bytes(32)
        check_prev(reused, dict(prev_bytes=2**64 - 1, prev_sha256='00' * 32, prev_reused_loaded=True))
        missing = bytes([1, 2]) + bytes(46)
        check_prev(missing, dict(prev_bytes=None, prev_sha256=None, prev_reused_loaded=None))
        check_prev(bytes([1, 1]) + bytes(46), dict(prev_bytes=None, prev_sha256=None, prev_reused_loaded=None))
        for bit in (4, 8, 16, 32, 64, 128):
            check_prev(missing[:2] + bytes([bit]) + missing[3:])
        check_prev(streamed, PREV_WRONG='1')
        check_prev(streamed[:-1])
        check_prev(streamed + b'\0')
        for offset, value in [(0, 0), (0, 2), (1, 4), (15, 0),
                              *((2, 1 | bit) for bit in (4, 8, 16, 32, 64, 128)),
                              *((i, 1) for i in range(3, 8))]:
            check_prev(streamed[:offset] + bytes([value]) + streamed[offset+1:])
        for offset in (2, 8, 15, 16, 47):
            check_prev(missing[:offset] + b'\x02' + missing[offset+1:])

        for count in (0, 1, 2, 15):
            result = run(COUNT=str(count))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout), dict(guard_healthy=True, attempts=count,
                             macos_attempts=0, bundle_attempts=count, prev_latched=count >= 2,
                             active_bundle=None, trial=False, trial_acked=False, selector=0,
                             fastboot=False, write_provider='unsupported'))
        for env in (dict(NO_SERVICE='1'), dict(ERROR='1'), dict(MISSING='ota-status'),
                    dict(MISSING='trial'), dict(MISSING='selector'), dict(BAD_TYPE='1'),
                    dict(COUNT='16'), dict(COUNT='-1')):
            result = run(**env)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertFalse(result.stdout)
        self.assertEqual(run('clear-attempts').returncode, 2)

    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        cls.work = Path(cls._tmp.name)
        cls.bin = cls.work / "boot-switch"
        subprocess.run(
            [sys.executable, str(REPO / "tools/boot-switch/build.py"), "--host", str(cls.bin),
             str(REPO / "boards/piano/board.toml"), "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
            check=True,
        )
        cls.helper = cls.work / "mb_helper"
        helper_src = cls.work / "mb_helper.c"
        helper_src.write_text(MAILBOX_HELPER_C, encoding="utf-8")
        subprocess.run(
            ["cc", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             f"-DSDAM_BASE={SDAM_OFFSET:#x}u",
             f"-DSDAM_STAGE_BASE={SDAM_STAGE_OFFSET:#x}u",
             f"-I{REPO / 'boot/stage0'}", str(helper_src), "-o", str(cls.helper)],
            check=True,
        )

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def run_switch(self, *args, extra_env=None, check: bool = True):
        env = dict(os.environ, BOOT_SWITCH_CONFIG_PY=str(REPO / "boot/menu/config.py"))
        if extra_env:
            env.update(extra_env)
        return subprocess.run([str(self.bin), *args], env=env, text=True, capture_output=True, check=check)

    def test_list_and_default_via_config_py(self):
        cfg = self.work / "unixnu.toml"
        cfg.write_text(
            menu_config.generate_unixnu_toml(("macos", "linux", "android"), default="macos", timeout=3, title="Pad"),
            encoding="utf-8",
        )
        self.assertEqual(self.run_switch("list", "--config", str(cfg)).stdout, "* macos\n  linux\n  android\ntimeout=3\n")

        self.run_switch("default", "ubuntu", "--config", str(cfg))
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "linux")

        self.run_switch("default", "android", "--config", str(cfg))
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "android")

        single = self.work / "single.toml"
        single.write_text(menu_config.generate_unixnu_toml(("macos",), title="Pad"), encoding="utf-8")
        self.assertNotEqual(self.run_switch("default", "android", "--config", str(single), check=False).returncode, 0)

    @staticmethod
    def _make_sdam_blob(periph_type=SDAM_HEADER_VALUE):
        buf = bytearray(128)
        buf[SDAM_HEADER_OFFSET] = periph_type
        return bytes(buf)

    def test_next_write_readback_and_clear_attempts(self):
        mb = self.work / "sdam2.bin"
        mb.write_bytes(self._make_sdam_blob())

        subprocess.run([str(self.helper), "seed-guard", str(mb)], check=True)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=0:0 guard=1:1/1/2/3",
        )

        for name, expected_id in (("android", 1), ("ubuntu", 3), ("macos", 2), ("menu", 4)):
            self.run_switch("next", name, "--no-reboot", "--mailbox-file", str(mb))
            self.assertEqual(
                subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
                f"req=1:{expected_id} guard=0:0/0/0/0",
            )

        dumped = self.run_switch("dump", "--mailbox-file", str(mb)).stdout
        self.assertIn(f"offset=0x{SDAM_OFFSET:02x}\n", dumped)
        self.assertIn("mailbox=04fb000000000000\n", dumped)
        self.assertRegex(dumped, r"(?m)^sdam=[0-9a-f]{128}$")

        subprocess.run([str(self.helper), "seed-guard", str(mb)], check=True)
        self.run_switch("clear-attempts", "--mailbox-file", str(mb))
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=1:4 guard=0:0/0/0/0",
        )

        bad_type = self.work / "not-sdam.bin"
        bad_type.write_bytes(self._make_sdam_blob(periph_type=0x00))
        bad_sdam = self.run_switch("next", "macos", "--no-reboot", "--mailbox-file", str(bad_type), check=False)
        self.assertNotEqual(bad_sdam.returncode, 0)
        self.assertIn("failed SDAM header check", bad_sdam.stderr)

        bad_dump = self.run_switch("dump", "--mailbox-file", str(bad_type), check=False)
        self.assertNotEqual(bad_dump.returncode, 0)
        self.assertIn("failed SDAM header check", bad_dump.stderr)

        bad = self.run_switch("next", "windows", "--no-reboot", "--mailbox-file", str(mb), check=False)
        self.assertEqual(bad.returncode, 2)

    def test_sdam_sysfs_discovery(self):
        sysfs = self.work / "sysfs"
        nvmem_root = sysfs / "nvmem"
        nvmem_root.mkdir(parents=True)
        dt_base = sysfs / "firmware/devicetree/base/soc@0/spmi@c400000"

        def add_sdam(idx, rel_path, periph_type=SDAM_HEADER_VALUE):
            dt_node = dt_base / rel_path
            dt_node.mkdir(parents=True)
            dev = nvmem_root / f"spmi_sdam{idx}"
            dev.mkdir()
            (dev / "of_node").symlink_to(dt_node)
            nvmem = dev / "nvmem"
            nvmem.write_bytes(self._make_sdam_blob(periph_type))
            return nvmem

        # Real sysfs DT nodes have no `compatible` file under pmic@0; matching uses
        # the resolved of_node suffix (`pmic@0/nvram@7100`) and header byte (0x44 == 0x04).
        wrong_pmic = add_sdam(0, "pmic@1/nvram@7100")
        wrong_sdam = add_sdam(1, "pmic@0/nvram@7000")
        wrong_hdr = add_sdam(2, f"alt/{SDAM_OF_SUFFIX}", periph_type=0x02)
        good_sdam = add_sdam(3, SDAM_OF_SUFFIX)

        subprocess.run([str(self.helper), "seed-guard", str(good_sdam)], check=True)
        self.run_switch("next", "linux", "--no-reboot", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)})
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(good_sdam)], text=True).strip(),
            "req=1:3 guard=0:0/0/0/0",
        )
        dumped = self.run_switch("dump", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)}).stdout
        self.assertIn("mailbox=03fc000000000000\n", dumped)

        subprocess.run([str(self.helper), "seed-guard", str(good_sdam)], check=True)
        self.run_switch("clear-attempts", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)})
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(good_sdam)], text=True).strip(),
            "req=1:3 guard=0:0/0/0/0",
        )
        self.assertEqual(wrong_pmic.read_bytes(), self._make_sdam_blob())
        self.assertEqual(wrong_sdam.read_bytes(), self._make_sdam_blob())
        self.assertEqual(wrong_hdr.read_bytes(), self._make_sdam_blob(periph_type=0x02))

        # Sysfs discovery for read-only 2-byte boot-stage readout.
        blob = bytearray(good_sdam.read_bytes())
        blob[SDAM_STAGE_OFFSET] = 0xB3
        blob[SDAM_STAGE_OFFSET + 1] = 0xB4
        good_sdam.write_bytes(bytes(blob))
        out = self.run_switch("boot-stage", extra_env={"BOOT_SWITCH_NVMEM_DIR": str(nvmem_root)}).stdout.strip()
        self.assertEqual(out, f"boot-stage: previous=xnu (0xb4) current=darwinboot (0xb3) offset=0x{SDAM_STAGE_OFFSET:02x}")
        self.assertEqual(good_sdam.read_bytes()[SDAM_STAGE_OFFSET], 0xB3)
        self.assertEqual(good_sdam.read_bytes()[SDAM_STAGE_OFFSET + 1], 0xB4)

        # A matching of_node suffix with header != 0x04 must never be selected.
        bad_root = self.work / "nvmem-bad-hdr"
        bad_root.mkdir()
        bad_dt = self.work / "dt-bad" / SDAM_OF_SUFFIX
        bad_dt.mkdir(parents=True)
        bad_dev = bad_root / "spmi_sdam0"
        bad_dev.mkdir()
        (bad_dev / "of_node").symlink_to(bad_dt)
        bad_nvmem = bad_dev / "nvmem"
        bad_nvmem.write_bytes(self._make_sdam_blob(periph_type=0x02))
        rejected = self.run_switch("next", "linux", "--no-reboot",
                                   extra_env={"BOOT_SWITCH_NVMEM_DIR": str(bad_root)}, check=False)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("not found", rejected.stderr)
        self.assertEqual(bad_nvmem.read_bytes(), self._make_sdam_blob(periph_type=0x02))

    def test_lsblk_esp_verification_gate(self):
        fake_bin = self.work / "bin"
        fake_bin.mkdir(exist_ok=True)
        fake_dev = self.work / "fake-esp"
        fake_dev.write_bytes(b"")
        fake_lsblk = fake_bin / "lsblk"

        for line in (
            "7c3457ef-0000-11aa-aa11-00306543ecac macos_esp",
            "c12a7328-f81f-11d2-ba4b-00a0c93ec93b linux_rootfs",
            "",
        ):
            fake_lsblk.write_text(f"#!/bin/sh\nprintf '%s\\n' '{line}'\n", encoding="utf-8")
            fake_lsblk.chmod(0o755)
            res = self.run_switch(
                "list",
                extra_env={"BOOT_SWITCH_ESP_LINK": str(fake_dev), "PATH": f"{fake_bin}:{os.environ['PATH']}"},
                check=False,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("failed lsblk EFI System Partition", res.stderr)

    def test_boot_stage_read_rotation_and_foreign_guard(self):
        mb = self.work / "stage-sdam2.bin"
        mb.write_bytes(self._make_sdam_blob())

        # --no-clear is removed; CLI must reject it.
        rejected = self.run_switch("boot-stage", "--no-clear", "--mailbox-file", str(mb), check=False)
        self.assertNotEqual(rejected.returncode, 0)

        # Empty (0x00, 0x00): reports previous=none current=none and leaves bytes untouched.
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=none (0x00) current=none (0x00) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Consecutive persistent boots: boot 1 stops at 0xB3, boot 2 Stage 0 rotates 0xB3 into +1.
        for code in (0xB1, 0xB2, 0xB3):
            subprocess.run([str(self.helper), "write-stage", str(mb), hex(code)], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=none (0x00) current=darwinboot (0xb3) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )
        subprocess.run([str(self.helper), "write-stage", str(mb), "0xB1"], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=darwinboot (0xb3) current=stage0 (0xb1) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Same-boot duplicate 0xB2 writes do not rotate +1, then reaching 0xB4 keeps +1=0xB3.
        for code in (0xB2, 0xB2, 0xB3, 0xB4):
            subprocess.run([str(self.helper), "write-stage", str(mb), hex(code)], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=darwinboot (0xb3) current=xnu (0xb4) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Temporary fastboot boot (no Stage 0): +0=0xB4, launcher writes 0xB2 -> +1=0xB4, +0=0xB2.
        subprocess.run([str(self.helper), "write-stage", str(mb), "0xB2"], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=xnu (0xb4) current=uefi (0xb2) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )
        # Re-writing 0xB2 in the same temp boot keeps +1=0xB4 intact.
        subprocess.run([str(self.helper), "write-stage", str(mb), "0xB2"], check=True)
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=xnu (0xb4) current=uefi (0xb2) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )

        # Reading does not alter SDAM bytes or adjacent mailbox bytes.
        blob = bytearray(self._make_sdam_blob())
        blob[SDAM_OFFSET] = 0x02
        blob[SDAM_STAGE_OFFSET] = 0xB2
        blob[SDAM_STAGE_OFFSET + 1] = 0xB3
        mb.write_bytes(bytes(blob))
        self.assertEqual(
            self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
            f"boot-stage: previous=darwinboot (0xb3) current=uefi (0xb2) offset=0x{SDAM_STAGE_OFFSET:02x}",
        )
        after = mb.read_bytes()
        self.assertEqual(after[SDAM_STAGE_OFFSET], 0xB2)
        self.assertEqual(after[SDAM_STAGE_OFFSET + 1], 0xB3)
        self.assertEqual(after[SDAM_OFFSET], 0x02)

        # Foreign bytes in +0 or +1 are reported as foreign and writes leave both bytes untouched.
        for off_idx in (0, 1):
            blob = bytearray(self._make_sdam_blob())
            blob[SDAM_STAGE_OFFSET] = 0x5A if off_idx == 0 else 0xB2
            blob[SDAM_STAGE_OFFSET + 1] = 0xB1 if off_idx == 0 else 0x5A
            mb.write_bytes(bytes(blob))
            for stage_val in ("0xB1", "0xB3"):
                res = subprocess.run([str(self.helper), "write-stage", str(mb), stage_val])
                self.assertNotEqual(res.returncode, 0)
            after_foreign = mb.read_bytes()
            self.assertEqual(after_foreign[SDAM_STAGE_OFFSET], blob[SDAM_STAGE_OFFSET])
            self.assertEqual(after_foreign[SDAM_STAGE_OFFSET + 1], blob[SDAM_STAGE_OFFSET + 1])
            expected_prev = "stage0 (0xb1)" if off_idx == 0 else "foreign (0x5a)"
            expected_cur = "foreign (0x5a)" if off_idx == 0 else "uefi (0xb2)"
            self.assertEqual(
                self.run_switch("boot-stage", "--mailbox-file", str(mb)).stdout.strip(),
                f"boot-stage: previous={expected_prev} current={expected_cur} offset=0x{SDAM_STAGE_OFFSET:02x}",
            )

    def test_installed_os_inventory_from_device_tree(self):
        dt = self.work / "fake-dt"
        chosen = dt / "chosen"
        chosen.mkdir(parents=True)
        prop = chosen / "piano,installed-os"

        cfg = self.work / "inv-unixnu.toml"
        cfg.write_text(
            menu_config.generate_unixnu_toml(("macos", "linux", "android"), default="macos", timeout=3, title="Pad"),
            encoding="utf-8",
        )
        mb = self.work / "inv-sdam2.bin"
        mb.write_bytes(self._make_sdam_blob())
        env = {"BOOT_SWITCH_DT_DIR": str(dt)}

        # macOS + Linux only (0x0c = (1<<2) | (1<<3)): android is filtered out of list and rejected by default/next.
        prop.write_bytes(struct.pack(">I", (1 << 2) | (1 << 3)))
        self.assertEqual(
            self.run_switch("list", "--config", str(cfg), extra_env=env).stdout,
            "* macos\n  linux\ntimeout=3\n",
        )

        rej_def = self.run_switch("default", "android", "--config", str(cfg), extra_env=env, check=False)
        self.assertNotEqual(rej_def.returncode, 0)
        self.assertIn("not installed", rej_def.stderr)
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "macos")

        self.run_switch("default", "ubuntu", "--config", str(cfg), extra_env=env)
        self.assertEqual(menu_config.parse_unixnu_toml(cfg.read_text(encoding="utf-8"))["default"], "linux")

        rej_next = self.run_switch("next", "android", "--no-reboot", "--mailbox-file", str(mb), extra_env=env, check=False)
        self.assertNotEqual(rej_next.returncode, 0)
        self.assertIn("not installed", rej_next.stderr)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=0:0 guard=0:0/0/0/0",
        )

        # Installed OS and `menu` are accepted by `next`.
        self.run_switch("next", "macos", "--no-reboot", "--mailbox-file", str(mb), extra_env=env)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=1:2 guard=0:0/0/0/0",
        )
        self.run_switch("next", "menu", "--no-reboot", "--mailbox-file", str(mb), extra_env=env)
        self.assertEqual(
            subprocess.check_output([str(self.helper), "read", str(mb)], text=True).strip(),
            "req=1:4 guard=0:0/0/0/0",
        )

        # Empty mask (0): list omits all OS entries; next rejects macos/linux/android.
        prop.write_bytes(struct.pack(">I", 0))
        self.assertEqual(self.run_switch("list", "--config", str(cfg), extra_env=env).stdout, "timeout=3\n")
        for target in ("macos", "linux", "android"):
            res = self.run_switch("next", target, "--no-reboot", "--mailbox-file", str(mb), extra_env=env, check=False)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("not installed", res.stderr)

        # Malformed (non-4-byte) piano,installed-os fails closed.
        prop.write_bytes(b"\x00\x0c")
        for args in (
            ("list", "--config", str(cfg)),
            ("default", "macos", "--config", str(cfg)),
            ("next", "macos", "--no-reboot", "--mailbox-file", str(mb)),
        ):
            res = self.run_switch(*args, extra_env=env, check=False)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("expected 4 bytes", res.stderr)

        # sync-desktop-links manages /run/piano/boot/<os> TryExec symlinks matching the .desktop files.
        sync_tool = REPO / "tools/boot-switch/linux/sync-desktop-links"
        run_dir = self.work / "run-boot"
        prop.write_bytes(struct.pack(">I", (1 << 2) | (1 << 3)))  # macOS + Linux, no Android
        subprocess.run(
            [sys.executable, str(sync_tool), "--dt-prop", str(prop), "--run-dir", str(run_dir), "--target", str(self.bin)],
            check=True,
        )
        self.assertEqual(os.readlink(run_dir / "macos"), str(self.bin))
        self.assertFalse((run_dir / "android").exists())

        prop.write_bytes(struct.pack(">I", (1 << 1) | (1 << 3)))  # Android + Linux, no macOS
        subprocess.run(
            [sys.executable, str(sync_tool), "--dt-prop", str(prop), "--run-dir", str(run_dir), "--target", str(self.bin)],
            check=True,
        )
        self.assertFalse((run_dir / "macos").exists())
        self.assertEqual(os.readlink(run_dir / "android"), str(self.bin))

        self.assertIn("TryExec=/run/piano/boot/macos",
                      (REPO / "tools/boot-switch/linux/org.piano.boot.macos.desktop").read_text(encoding="utf-8"))
        self.assertIn("TryExec=/run/piano/boot/android",
                      (REPO / "tools/boot-switch/linux/org.piano.boot.android.desktop").read_text(encoding="utf-8"))

    def test_linux_install_removes_retired_coexistence_artifacts(self):
        install_script = REPO / "tools/boot-switch/linux/install"
        subprocess.run(["sh", "-n", str(install_script)], check=True)

        destdir = self.work / "install-destdir"
        retired_files = (
            destdir / "usr/lib/piano/switch/ubuntu-set.d/50-piano-macos",
            destdir / "usr/share/applications/org.piano.macos.restart.desktop",
            destdir / "usr/share/polkit-1/actions/org.piano.macos.restart.policy",
            destdir / "usr/libexec/piano-macos/restart",
            destdir / "usr/libexec/piano-macos/reboot-macos",
            destdir / "usr/lib/piano/coexist/compose-coexist",
            destdir / "usr/lib/piano/coexist/avbtool.py",
        )
        for path in retired_files:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("legacy\n", encoding="utf-8")

        env = dict(os.environ, DESTDIR=str(destdir), BOOT_SWITCH_BIN=str(self.bin))
        subprocess.run(["sh", str(install_script)], env=env, check=True)

        for path in retired_files:
            self.assertFalse(path.exists(), f"retired file remained: {path}")
        self.assertFalse((destdir / "usr/libexec/piano-macos").exists())
        self.assertFalse((destdir / "usr/lib/piano/coexist").exists())

        installed_files = (
            destdir / "usr/bin/boot-switch",
            destdir / "usr/share/applications/org.piano.boot.macos.desktop",
            destdir / "usr/share/applications/org.piano.boot.android.desktop",
            destdir / "usr/share/polkit-1/actions/org.piano.boot.switch.policy",
            destdir / "usr/lib/piano/boot-switch/layouts.py",
            destdir / "usr/lib/piano/boot-switch/config.py",
            destdir / "usr/lib/piano/boot-switch/stage-uefi-linux",
            destdir / "usr/lib/piano/boot-switch/sync-desktop-links",
        )
        for path in installed_files:
            self.assertTrue(path.is_file(), f"missing installed file: {path}")
        self.assertEqual(
            os.readlink(destdir / "usr/lib/piano/switch/ubuntu-set.d/50-piano-uefi"),
            "/usr/lib/piano/boot-switch/stage-uefi-linux",
        )

        subprocess.run(["sh", str(install_script), "--uninstall"], env=env, check=True)
        for path in installed_files:
            self.assertFalse(path.exists(), f"file remained after uninstall: {path}")
        self.assertFalse((destdir / "usr/lib/piano/switch/ubuntu-set.d/50-piano-uefi").is_symlink())

    def test_has_mount_opt_exact_token_matching(self):
        src = (REPO / "tools/boot-switch/boot-switch.c").read_text(encoding="utf-8")
        self.assertIn('has_mount_opt(opts, "rw")', src)
        start = src.index("static int has_mount_opt(")
        end = src.index("\n}\n", start) + 3
        fn = src[start:end]
        driver = self.work / "test_mount_opt.c"
        exe = self.work / "test_mount_opt"
        driver.write_text(
            "#include <assert.h>\n#include <stddef.h>\n#include <string.h>\n"
            + fn
            + """
int main(void)
{
    assert(has_mount_opt("rw", "rw") == 1);
    assert(has_mount_opt("rw,relatime", "rw") == 1);
    assert(has_mount_opt("relatime,rw,errors=remount-ro", "rw") == 1);
    assert(has_mount_opt("relatime,rw", "rw") == 1);
    assert(has_mount_opt("relatime,,rw", "rw") == 1);
    assert(has_mount_opt(NULL, "rw") == 0);
    assert(has_mount_opt("rw", NULL) == 0);
    assert(has_mount_opt(NULL, NULL) == 0);
    assert(has_mount_opt("rw", "") == 0);
    assert(has_mount_opt("", "") == 0);
    assert(has_mount_opt("", "rw") == 0);
    assert(has_mount_opt("ro", "rw") == 0);
    assert(has_mount_opt("rwx", "rw") == 0);
    assert(has_mount_opt("norw", "rw") == 0);
    assert(has_mount_opt("rw_foo", "rw") == 0);
    assert(has_mount_opt("foo,ro", "rw") == 0);
    assert(has_mount_opt("ro,rwx,norw,rw_foo,rw=1", "rw") == 0);
    return 0;
}
""",
            encoding="utf-8",
        )
        subprocess.run(
            ["cc", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             str(driver), "-o", str(exe)],
            check=True,
        )
        subprocess.run([str(exe)], check=True)

    def test_find_existing_mount_long_options_line(self):
        src = (REPO / "tools/boot-switch/boot-switch.c").read_text(encoding="utf-8")
        self.assertIn("getline(", src)
        snippets = []
        for sig in (
            "static int has_mount_opt(",
            "static char *next_mount_field(",
            "static int find_existing_mount_file(",
        ):
            start = src.index(sig)
            end = src.index("\n}\n", start) + 3
            snippets.append(src[start:end])

        mounts = self.work / "fake_mounts"
        long_opts = "ro," + ",".join(f"opt{i}=xxxxxxxxxx" for i in range(25))  # > 300 bytes
        self.assertGreater(len(long_opts), 300)
        long_rw_opts = long_opts + ",rw"
        mounts.write_text(
            f"/dev/other_long /mnt/other ext4 {long_opts} 0 0\n"
            "/dev/short_bad /mnt/bad\n"
            "/dev/target_ro /mnt/target_ro vfat ro,relatime 0 0\n"
            "/dev/target_esp /mnt/target_esp vfat rw,relatime 0 0\n"
            f"/dev/target_long_rw /mnt/target_long_rw vfat {long_rw_opts} 0 0\n",
            encoding="utf-8",
        )

        driver = self.work / "test_find_mount.c"
        exe = self.work / "test_find_mount"
        driver.write_text(
            "#include <assert.h>\n"
            "#include <limits.h>\n"
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#ifndef PATH_MAX\n#define PATH_MAX 4096\n#endif\n"
            + "\n".join(snippets)
            + f"""
int main(void)
{{
    char mnt[PATH_MAX];
    assert(find_existing_mount_file("{mounts}", "/dev/target_esp", 1, mnt, sizeof(mnt)) == 1);
    assert(strcmp(mnt, "/mnt/target_esp") == 0);
    assert(find_existing_mount_file("{mounts}", "/dev/target_long_rw", 1, mnt, sizeof(mnt)) == 1);
    assert(strcmp(mnt, "/mnt/target_long_rw") == 0);
    assert(find_existing_mount_file("{mounts}", "/dev/target_ro", 1, mnt, sizeof(mnt)) == 0);
    assert(find_existing_mount_file("{mounts}", "/dev/target_ro", 0, mnt, sizeof(mnt)) == 1);
    assert(strcmp(mnt, "/mnt/target_ro") == 0);
    assert(find_existing_mount_file("{mounts}", "/dev/missing", 0, mnt, sizeof(mnt)) == 0);
    return 0;
}}
""",
            encoding="utf-8",
        )
        subprocess.run(
            ["cc", "-std=c11", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             str(driver), "-o", str(exe)],
            check=True,
        )
        subprocess.run([str(exe)], check=True)

    def test_no_strcpy_and_macos_rollback(self):
        src = (REPO / "tools/boot-switch/boot-switch.c").read_text(encoding="utf-8")
        self.assertNotIn("strcpy(", src)
        self.assertIn('macos_kext_op("request-next", CFSTR("none"))', src)


if __name__ == "__main__":
    unittest.main()
