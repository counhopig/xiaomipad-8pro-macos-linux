# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare the sanitized codec with independently constructed wire images."""
from pathlib import Path
from struct import pack, unpack
from subprocess import check_output, run
from tempfile import TemporaryDirectory

DRIVER = r"""
#include "nat.h"
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    int hi, lo;
    while ((hi = getchar()) != EOF) {
        if ((lo = getchar()) == EOF) return 1;
        size_t n = hi * 256 + lo;
        uint8_t *p = malloc(n ? n : 1);
        if (!p || fread(p, 1, n, stdin) != n) return 1;
        enum nat_result r = nat_frame(p, &n);
        putchar(r == NAT_DROP ? 'D' : r == NAT_REPLY ? 'R' : r == NAT_DHCP ? 'H' : '?');
        putchar(n >> 8);
        putchar(n & 255);
        if (fwrite(p, 1, n, stdout) != n) return 1;
        free(p);
    }
    return ferror(stdin) || fflush(stdout);
}
"""

GUEST = bytes.fromhex("020000000003")
ROUTER = bytes.fromhex("020000000002")
BCAST = b"\xff" * 6
GIP = bytes([10, 0, 2, 15])
RIP = bytes([10, 0, 2, 2])
ZERO = bytes(4)
OTHER = bytes([10, 0, 2, 3])


def checksum(data):
    data += bytes(len(data) % 2)
    total = sum(unpack(f"!{len(data)//2}H", data))
    while total > 65535:
        total = (total >> 16) + (total & 65535)
    return pack("!H", 65535 - total)


def replace(data, offset, field):
    return data[:offset] + field + data[offset + len(field):]


def arp(sender=GIP, target=RIP, mac=GUEST):
    return (BCAST + GUEST + pack("!HHHBBH", 0x806, 1, 0x800, 6, 4, 1)
            + mac + sender + bytes(6) + target)


def ipv4(body, src=GIP, dst=RIP, flags=0, version=0x45, length=None,
         ttl=37, proto=1, eth=ROUTER + GUEST):
    header = pack("!BBHHHBBH4s4s", version, 0, 20 + len(body) if length is None else length,
                  123, flags, ttl, proto, 0, src, dst)
    return eth + b"\x08\x00" + replace(header, 10, checksum(header)) + body


def echo(payload=b"", kind=8, code=0):
    body = pack("!BBHHH", kind, code, 0, 0xface, 1234) + payload
    return replace(body, 2, checksum(body))


cases = []


def drop(*frames):
    cases.extend((frame, b"D", frame) for frame in frames)


for sender in (GIP, ZERO):
    reply = (GUEST + ROUTER + bytes.fromhex("08060001080006040002")
             + ROUTER + RIP + GUEST + sender)
    for dst in (BCAST, ROUTER):
        cases.append((dst + arp(sender)[6:] + bytes(18), b"R", reply))
    cases.append((arp(sender), b"R", reply))

drop(arp(target=OTHER), arp(sender=OTHER), arp(mac=ROUTER), replace(arp(), 6, ROUTER))
for i in range(14, 22):
    drop(replace(arp(), i, b"\xff"))

for size in (0, 1, 2, 7, 63, 512, 1471, 1472):
    data = bytes(i % 256 for i in range(size))
    for flags in (0, 0x4000):
        request = ipv4(echo(data), flags=flags)
        reply = ipv4(echo(data, 0), RIP, GIP, flags, ttl=64, eth=GUEST + ROUTER)
        cases.append((request, b"R", reply))
        cases.append((request.ljust(60, b"\xaa"), b"R", reply))
        drop(request + bytes(1515 - len(request)))

# The reply sum 0x1ffff needs two carry folds to give checksum 0xfffe.
data = bytes.fromhex("ffff0060")
reply = ipv4(echo(data, 0), RIP, GIP, ttl=64, eth=GUEST + ROUTER)
cases.append((ipv4(echo(data)), b"R", reply))

body = echo(b"abc")
ping = ipv4(body)
for frame in (arp(), ping):
    drop(*(frame[:i] for i in range(len(frame))))
    drop(replace(frame, 0, GUEST), replace(frame, 0, b"\x01"), replace(frame, 12, b"\x86\xdd"))
drop(replace(ping, 6, ROUTER), replace(ping, 0, BCAST), replace(ping, 22, b"\x42"),
     ipv4(body[:-1] + b"d"), ipv4(echo(kind=0)), ipv4(echo(code=1)), ipv4(body, ttl=0),
     ipv4(body, proto=6), ipv4(body, src=OTHER), ipv4(body, src=ZERO))
for dst in (OTHER, bytes([224, 1, 2, 3]), BCAST[:4], GIP[:3] + b"\xff"):
    drop(ipv4(body, dst=dst))
for version in (0x65, 0x44, 0x46, 0x4f):
    drop(ipv4(body, version=version))
for length in (0, 19, 20, 27, 32, 65535):
    drop(ipv4(body, length=length))
for flags in (1, 0x2000, 0x8000, 0x1fff):
    drop(ipv4(body, flags=flags))

boot = b"\x01\x01\x06" + bytes(25) + GUEST + bytes(202) + bytes.fromhex("63825363350101ff")
udp = pack("!HHHH", 68, 67, 8 + len(boot), 0) + boot
pseudo = ZERO + BCAST[:4] + pack("!HH", 17, len(udp))
for packet in (udp, replace(udp, 6, checksum(pseudo + udp))):
    discover = ipv4(packet, ZERO, BCAST[:4], proto=17, eth=BCAST + GUEST)
    cases.append((discover, b"H", discover))
    drop(ipv4(packet, OTHER, RIP, proto=17), ipv4(packet, ZERO, OTHER, proto=17))
# Leave the UDP checksum zero to isolate BOOTP op, htype and hlen.
for offset, value in ((8, 2), (9, 2), (10, 5)):
    drop(ipv4(replace(udp, offset, bytes([value])), ZERO, RIP, proto=17))
for invalid in (b"", udp[:7], udp[:-1], replace(udp, 0, bytes(2)), replace(udp, 2, bytes(2)),
                replace(udp, 4, bytes(2)), replace(udp, 6, b"\x12\x34"),
                replace(udp, 36, ROUTER), replace(udp, 244, ZERO)):
    drop(ipv4(invalid, ZERO, RIP, proto=17))

with TemporaryDirectory() as tmp:
    src = Path(__file__).resolve().parents[1] / "gunyah"
    exe = Path(tmp) / "nat"
    run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all", "-I", src, src / "frame.c", "-x", "c", "-", "-o", exe],
        input=DRIVER.encode(), check=True)
    stream = b"".join(pack("!H", len(frame)) + frame for frame, _, _ in cases)
    output = check_output([exe], input=stream, timeout=15)

for i, (frame, status, expected) in enumerate(cases):
    record = status + pack("!H", len(expected)) + expected
    if not output.startswith(record):
        raise AssertionError(f"case {i}, input {frame.hex()}, expected {record.hex()}, "
                             f"got {output[:len(record)].hex()}")
    if status == b"R" and expected[12:14] == b"\x08\x00":
        assert checksum(output[17:37]) == checksum(output[37:len(record)]) == bytes(2)
    output = output[len(record):]
assert not output
print(f"gh-nat passed {len(cases)} wire cases")
