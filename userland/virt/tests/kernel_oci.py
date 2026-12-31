# SPDX-License-Identifier: BSD-2-Clause-Patent
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

guest = Path(__file__).resolve().parents[1] / "guest"
script = guest / "kernel-oci.py"
verify = runpy.run_path(script)["verify"]

# Keep the expected profile independent of the fragment consumed by verify().
builtins = """
ARM64 SMP ARM64_4K_PAGES ARM_GIC_V3 ARM_PSCI_FW ARM_ARCH_TIMER PRINTK TTY SERIAL_8250
SERIAL_8250_CONSOLE SERIAL_EARLYCON SERIAL_AMBA_PL011 SERIAL_AMBA_PL011_CONSOLE
BLK_DEV_INITRD RD_GZIP BINFMT_ELF BINFMT_SCRIPT BLK_DEV VIRTIO_MENU VIRTIO VIRTIO_MMIO
VIRTIO_BLK VIRTIO_NET VIRTIO_CONSOLE HVC_DRIVER FUTEX EPOLL SIGNALFD TIMERFD EVENTFD
FILE_LOCKING MEMFD_CREATE INOTIFY_USER IKCONFIG IKCONFIG_PROC HW_RANDOM HW_RANDOM_VIRTIO

MULTIUSER SYSCTL PROC_FS SYSFS TMPFS TMPFS_XATTR TMPFS_POSIX_ACL SHMEM DEVTMPFS UNIX98_PTYS
POSIX_TIMERS HIGH_RES_TIMERS FHANDLE KEYS SECURITY EXT4_FS EXT4_FS_POSIX_ACL
EXT4_FS_SECURITY OVERLAY_FS RSEQ MEMBARRIER ADVISE_SYSCALLS
NETWORK_FILESYSTEMS NET_9P NET_9P_VIRTIO 9P_FS 9P_FS_POSIX_ACL

NAMESPACES UTS_NS IPC_NS PID_NS NET_NS USER_NS TIME_NS SYSVIPC POSIX_MQUEUE NET SECCOMP
SECCOMP_FILTER

CGROUPS CGROUP_SCHED FAIR_GROUP_SCHED CFS_BANDWIDTH CGROUP_PIDS CPUSETS MEMCG BLOCK
BLK_CGROUP BLK_DEV_THROTTLING BPF BPF_SYSCALL BPF_JIT CGROUP_BPF

NETDEVICES NET_CORE VETH BRIDGE BRIDGE_NETFILTER INET IPV6 UNIX PACKET NETFILTER
NETFILTER_ADVANCED NF_CONNTRACK NF_NAT NF_NAT_MASQUERADE

NF_TABLES NF_TABLES_IPV4 NF_TABLES_IPV6 NF_TABLES_INET NFT_CT NFT_NAT NFT_MASQ NFT_REDIR
NFT_LIMIT NFT_LOG NFT_REJECT NFT_REJECT_IPV4 NFT_REJECT_IPV6 NFT_REJECT_INET NFT_FIB
NFT_FIB_IPV4 NFT_FIB_IPV6 NFT_FIB_INET

NETFILTER_XTABLES NFT_COMPAT NETFILTER_XT_NAT NETFILTER_XT_MARK
NETFILTER_XT_TARGET_MASQUERADE NETFILTER_XT_MATCH_ADDRTYPE NETFILTER_XT_MATCH_CONNTRACK
NETFILTER_XT_MATCH_COMMENT NETFILTER_XT_MATCH_MULTIPORT NETFILTER_XT_MATCH_PHYSDEV
""".split()
enabled = [f"CONFIG_{name}=y" for name in builtins]
disabled = ["MODULES", "LOCALVERSION_AUTO", "NET_9P_FD"]
config = "\n".join(enabled + [f"# CONFIG_{name} is not set" for name in disabled])


def header(offset=0, size=128 << 20, flags=0):
    return struct.pack("<8xQQQ24x4s4x", offset, size, flags, b"ARMd")


class GuestKernel(unittest.TestCase):
    def test_profile(self):
        fragment = (guest / "oci-7.4.fragment").read_text()
        settings = [line for line in fragment.splitlines() if line.startswith("CONFIG_")]
        self.assertCountEqual(settings, enabled + [f"CONFIG_{name}=n" for name in disabled])

    def test_config(self):
        verify(config, header())
        for option in enabled:
            with self.subTest(option=option), self.assertRaises(ValueError):
                verify(config.replace(option, option[:-1] + "m"), header())
        with self.assertRaises(ValueError):
            verify(config.replace("# CONFIG_MODULES is not set", "CONFIG_MODULES=y"), header())
        with self.assertRaises(ValueError):
            verify(config + "\nCONFIG_MODULES=y", header())
        for option in config.splitlines():
            with self.subTest(missing=option), self.assertRaises(ValueError):
                verify(config.replace(option, ""), header())
        with self.assertRaises(ValueError):
            verify(config + "\nCONFIG_NET_9P_FD=y", header())

    def test_header(self):
        verify(config, header(size=64))
        for bad in (header()[:-1], bytes(64), header().replace(b"ARMd", b"BAD!"),
                    header(offset=1), header(flags=1),
                    header(size=63), header(size=(128 << 20) + 1)):
            with self.subTest(image=bad), self.assertRaises(ValueError):
                verify(config, bad)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            for args, missing in (([], ["--src", "--out"]), (["--src", tmp], ["--out"]),
                                  (["--out", tmp], ["--src"])):
                with self.subTest(args=args):
                    result = subprocess.run([sys.executable, "-B", script, *args],
                                            capture_output=True, text=True)
                    self.assertEqual(result.returncode, 2, result.stderr)
                    # The usage banner also lists flags that were supplied.
                    for flag in missing:
                        self.assertIn(flag, result.stderr.splitlines()[-1])


if __name__ == "__main__":
    unittest.main()
