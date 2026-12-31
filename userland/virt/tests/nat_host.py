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
        int a = getchar(), b = getchar();
        if (a == EOF || b == EOF) return 1;
        size_t capacity = a * 256 + b;
        uint8_t *p = malloc(capacity ? capacity : 1);
        if (!p || fread(p, 1, n, stdin) != n) return 1;
        enum nat_result r = nat_frame(p, &n, capacity);
        putchar(r == NAT_DROP ? 'D' : r == NAT_REPLY ? 'R' : '?');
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

ALL = BCAST[:4]
COOKIE = bytes.fromhex("63825363")
XID = 0x89abcdef


def option(code, data):
    return bytes([code, len(data)]) + data


def message(kind):
    return option(53, bytes([kind]))


def bootp(opts, xid=XID, flags=0, ci=ZERO, yi=ZERO, si=ZERO, op=1):
    return (pack("!BBBBIHH", op, 1, 6, 0, xid, 0, flags) + ci + yi + si + ZERO
            + GUEST + bytes(202) + COOKIE + opts)


def datagram(payload, src, dst, reply=False, checked=True):
    ports = (67, 68) if reply else (68, 67)
    udp = pack("!HHHH", *ports, len(payload) + 8, 0) + payload
    pseudo = src + dst + pack("!HH", 17, len(udp))
    value = checksum(pseudo + udp)
    return replace(udp, 6, b"\xff\xff" if value == bytes(2) else value) if checked else udp


def client(opts, xid=XID, flags=0, ci=ZERO, dst=ALL, checked=True):
    udp = datagram(bootp(opts, xid, flags, ci), ci, dst, checked=checked)
    return ipv4(udp, ci, dst, proto=17, eth=(BCAST if dst == ALL else ROUTER) + GUEST)


server = option(54, RIP)
address = option(50, GIP)
discover = message(1) + b"\xff"
request = message(3)
lease = (option(51, pack("!I", 3600)) + option(1, bytes([255, 255, 255, 0]))
         + option(3, RIP) + option(6, RIP))


def expect(frame, kind, dst, xid=XID, flags=0, ci=ZERO):
    opts = message(kind) + server + (b"" if kind == 6 else lease) + b"\xff"
    yi, si = (ZERO, ZERO) if kind == 6 else (GIP, RIP)
    payload = bootp(opts, xid, flags, ci, yi, si, 2).ljust(300, b"\0")
    udp = datagram(payload, RIP, dst, reply=True)
    eth = (BCAST if dst == ALL else GUEST) + ROUTER
    cases.append((frame, b"R", ipv4(udp, RIP, dst, ttl=64, proto=17, eth=eth)))


expect(client(discover), 2, GIP)
# This xid yields a zero UDP checksum, encoded as all ones (RFC 768).
expect(client(discover, 0xa84f), 2, GIP, 0xa84f)
assert cases[-1][2][40:42] == b"\xff\xff"
expect(client(discover, checked=False), 2, GIP)
expect(client(discover, 42, 0x8000), 2, ALL, 42, 0x8000)
expect(client(b"\0" + message(1) + option(55, b"\x01\x03\x06") + b"\0\xff" + bytes(80)), 2, GIP)
expect(client(discover.ljust(1232, b"\0")), 2, GIP)
drop(client(discover.ljust(1233, b"\0")))
drop(client(message(1) + server + b"\xff"))
expect(client(request + server + address + b"\xff", flags=0x8000), 5, ALL, flags=0x8000)
expect(client(request + address + b"\xff"), 5, GIP)
for dst in (RIP, ALL):
    expect(client(request + b"\xff", ci=GIP, dst=dst), 5, GIP, ci=GIP)
expect(client(request + b"\xff", flags=0x8000, ci=GIP), 5, GIP, flags=0x8000, ci=GIP)
expect(client(request + option(50, OTHER) + server + b"\xff"), 6, ALL)
expect(client(request + option(50, OTHER) + b"\xff"), 6, ALL)
# Keep a valid source while exercising an incorrect renewal ciaddr.
bad = bootp(request + b"\xff", ci=OTHER)
expect(ipv4(datagram(bad, GIP, RIP), proto=17), 6, ALL)
for ip in (GIP, OTHER):
    drop(client(request + option(50, ip) + option(54, OTHER) + b"\xff"))

valid = request + address + server + b"\xff"
for i in range(len(valid)):
    drop(client(valid[:i]), client(valid[:i]) + valid[i:])
for opts in (b"\xff", b"\0\0", b"\x35\0\xff", b"\x35\x02\x01\0\xff",
             message(1) + discover, request + address + valid[3:], request + server + valid[3:],
             request + b"\xff", request + server + b"\xff", message(1) + b"\x37\xff\xff",
             message(1) + option(52, b"\x01") + b"\xff"):
    drop(client(opts))
for kind in (0, 2, 4, 5, 6, 7, 8, 255):
    drop(client(message(kind) + b"\xff"))
for size in (1, 3, 5, 255):
    for code in (50, 54):
        data = (GIP if code == 50 else RIP).ljust(size, b"\0")[:size]
        drop(client(request + (address if code == 54 else b"") + option(code, data) + b"\xff"))
drop(client(valid, ci=GIP), client(discover, ci=GIP))
udp = datagram(bootp(discover), ZERO, ALL, checked=False)
drop(ipv4(udp, OTHER, RIP, proto=17), ipv4(udp, ZERO, OTHER, proto=17),
     ipv4(replace(udp, 32, OTHER), ZERO, RIP, proto=17))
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
         "-fno-sanitize-recover=all", "-I", src, src / "frame.c", src / "dhcp.c", "-x", "c", "-", "-o", exe],
        input=DRIVER.encode(), check=True)
    # Exercise drops with both exact ASan bounds and ample reply space.
    roomy = [(frame, status, expected) for frame, status, expected in cases
             if status == b"D" and len(frame) < 342 and frame[23:24] == b"\x11"]
    stream = b"".join(pack("!HH", len(frame), max(len(frame), len(expected))) + frame
                      for frame, _, expected in cases)
    stream += b"".join(pack("!HH", len(frame), 342) + frame for frame, _, _ in roomy)
    cases.extend(roomy)
    short = client(discover)
    stream += pack("!HH", len(short), 341) + short
    drop(short)
    output = check_output([exe], input=stream, timeout=15)

for i, (frame, status, expected) in enumerate(cases):
    record = status + pack("!H", len(expected)) + expected
    if not output.startswith(record):
        raise AssertionError(f"case {i}, input {frame.hex()}, expected {record.hex()}, "
                             f"got {output[:len(record)].hex()}")
    if status == b"R" and expected[12:14] == b"\x08\x00":
        assert checksum(output[17:37]) == bytes(2)
        body = output[37:len(record)]
        if output[26] == 17:
            assert body[6:8] != bytes(2)
            body = output[29:37] + pack("!HH", 17, len(body)) + body
        assert checksum(body) == bytes(2)
    output = output[len(record):]
assert not output
print(f"gh-nat passed {len(cases)} wire cases")
