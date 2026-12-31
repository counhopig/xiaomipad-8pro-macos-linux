# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare the sanitized codec with independently constructed wire images."""
import socket
import sys
from contextlib import ExitStack
from select import select
from pathlib import Path
from struct import pack, unpack
from subprocess import Popen, check_output, run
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
         ttl=37, proto=1, eth=ROUTER + GUEST, ident=123):
    header = pack("!BBHHHBBH4s4s", version, 0, 20 + len(body) if length is None else length,
                  ident, flags, ttl, proto, 0, src, dst)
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

src = Path(__file__).resolve().parents[1] / "gunyah"


def codec():
    with TemporaryDirectory() as tmp:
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

LOOP = r"""
#undef bind
#undef poll
#undef connect
#undef send
#undef recv
#define _POSIX_C_SOURCE 200809L
#include "nat.h"
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static int control, ports[4];
static unsigned tick, millis;

static int stream_fd = -1, blocked_sends;

static int writes_blocked(void)
{
    return tick == 162 || millis == 166300 || tick == 167 ||
           millis == 172000 || millis == 173000;
}

int test_bind(int fd, const struct sockaddr *addr, socklen_t len)
{
    const struct sockaddr_in *local = (const struct sockaddr_in *)addr;
    assert(local->sin_family == AF_INET && local->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    return bind(fd, addr, len);
}

ssize_t test_send(int fd, const void *data, size_t size, int flags)
{
    static int writes;
    if (fd == stream_fd) {
#ifdef __linux__
        assert(flags & MSG_NOSIGNAL);
#endif
        if (writes_blocked() || tick == 164) {
            if (tick == 162) blocked_sends++;
            errno = tick == 164 ? EPIPE : EAGAIN;
            return -1;
        }
        if (tick == 7537) size = 1; // Drain framed DNS one byte at a time.
        if (tick == 163) {
            if (++writes == 1) {
                errno = EINTR;
                return -1;
            }
            if (writes == 2) size = 317;
        }
    }
    return send(fd, data, size, flags);
}

ssize_t test_recv(int fd, void *data, size_t size, int flags)
{
    static int reads;
    if (fd == stream_fd && tick == 165 && reads < 2) {
        errno = reads++ ? EAGAIN : EINTR;
        return -1;
    }
    if (fd == stream_fd && millis == 166100) {
        errno = ECONNRESET;
        return -1;
    }
    if (fd == stream_fd && (millis == 7537100 || millis == 7537200)) {
        // Return the maximum prefix or the entire overlong reply in one read.
        static size_t used;
        size_t want = millis == 7537100 ? 2 : EXCESS_SIZE;
        assert(size >= want);
        ssize_t got = recv(fd, (char *)data + used, want - used, flags);
        if (got <= 0) return got;
        used += got;
        if (used < want) {
            errno = EAGAIN;
            return -1;
        }
        used = 0;
        if (want == 2) assert(write(control, "P", 1) == 1);
        return want;
    }
    ssize_t n = recv(fd, data, size, flags);
    if (fd == stream_fd && writes_blocked() && !n) assert(write(control, "E", 1) == 1);
    return n;
}

int test_poll(struct pollfd *fds, nfds_t n, int timeout)
{
    assert(timeout >= 0 && timeout <= 100);
    if (!millis) assert(timeout == 100);  // No TCP deadlines yet.
    static int interrupted;
    if (!interrupted) {
        interrupted = 1;
        errno = EINTR;
        return -1;
    }
    for (nfds_t i = 1; i < n; i++) {
        if (fds[i].fd < 0) continue;
        int flags = fcntl(fds[i].fd, F_GETFL);
        assert(flags >= 0 && (flags & O_NONBLOCK));
        if (i > UDP_SLOTS) assert(fcntl(fds[i].fd, F_GETFD) & FD_CLOEXEC);
        if (fds[i].fd == stream_fd && tick == 3911 && fds[i].events == POLLIN) {
            fds[i].revents = POLLHUP;
            return 1;
        }
        if (fds[i].fd == stream_fd && writes_blocked())
            fds[i].events &= ~POLLOUT;
        if (fds[i].events == POLLOUT && tick >= 150 && tick <= 160)
            fds[i].fd = -1;
    }
    if (millis == 168249) assert(timeout == 1);
    // Let control datagrams advance the fake clock without real sleeps.
    struct pollfd watched[4 + UDP_SLOTS + TCP_SLOTS];
    assert(n + 1 == sizeof watched / sizeof *watched);
    memcpy(watched, fds, n * sizeof *fds);
    watched[n] = (struct pollfd){control, POLLIN, 0};
    int ready = poll(watched, n + 1, timeout);
    memcpy(fds, watched, n * sizeof *fds);
    for (nfds_t i = 1; i < n; i++) {
        if (fds[i].fd == stream_fd && millis == 166200 && (fds[i].revents & POLLIN))
            fds[i].revents = POLLHUP;
        if (fds[i].events != POLLOUT || !fds[i].revents) continue;
        // Require SO_ERROR even if poll reports only writability on refusal.
        fds[i].revents = POLLOUT;
    }
    return ready;
}

uint32_t test_isn(uint16_t mss)
{
    if (mss == 733) return UINT32_MAX - 3;
    return mss == 536 ? UINT32_MAX : mss;
}

int test_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    assert(fcntl(fd, F_GETFL) & O_NONBLOCK);
    if (tick == 147) {
        errno = ECONNREFUSED;
        return -1;
    }
    int type;
    socklen_t size = sizeof type;
    assert(!getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size));
    if (type == SOCK_STREAM) stream_fd = fd;
    else if (stream_fd == fd) stream_fd = -1;
    return connect(fd, addr, len);
}

int test_clock(clockid_t id, struct timespec *t)
{
    if (id != CLOCK_MONOTONIC) abort();
    *t = (struct timespec){.tv_sec = tick, .tv_nsec = (millis % 1000) * 1000000};
    return 0;
}

void test_peer(struct sockaddr_in *peer)
{
    unsigned ip = ntohl(peer->sin_addr.s_addr);
    int port = ntohs(peer->sin_port);
    // Any disallowed address reaching connect fails before external I/O.
    if ((ip != 0x5db8d822 && ip != 0x5db8d823) || port < 7007 || port > 7010)
        abort();
    peer->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    peer->sin_port = htons(ports[port - 7007]);
}

struct sockaddr_in test_resolver(void)
{
    if (tick == 125) return (struct sockaddr_in){0};
    return (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(ports[tick >= 7532 && tick < 7538 ? 2 : 0]),
                                .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
}

static int count(void)
{
    int n = 0;
    for (int i = 0; i < 256; i++) n += fcntl(i, F_GETFD) >= 0;
    return n;
}

static int stop(void)
{
    struct pollfd p = {.fd = control, .events = POLLIN};
    if (poll(&p, 1, 0) <= 0) return 0;
    if (tick == 162) {
        assert(blocked_sends == 1);
        blocked_sends = 0;
    }
    if (read(control, &millis, sizeof millis) != sizeof millis) return 1;
    tick = millis / 1000;
    unsigned char n = count();
    if (write(control, &n, 1) != 1) abort();
    return 0;
}

// Inspect retained bytes and deadline rounding after a partial ACK.
static void partial_ack(int guest)
{
    static const uint8_t frame[] = {PARTIAL_ACK};
    struct flow *flows = calloc(TCP_SLOTS, sizeof *flows);
    assert(flows);
    struct flow *f = flows;
    f->state = ESTABLISHED;
    f->fd = guest;
    memcpy(f->tuple, frame + NAT_ETH + 16, 8);
    f->snd_una = UINT32_MAX - 2;
    f->snd_nxt = 2;
    memcpy(f->flight, "12345", 5);
    tcp_out(flows, frame, sizeof frame, 0, guest);
    assert(f->snd_una == 0 && f->snd_nxt == 2 && f->peer_win == 4096);
    assert(!memcmp(f->flight, "45", 2));
    assert(tcp_timeout(f, 0, 100) == 100);
    assert(tcp_timeout(f, 210999999, 100) == 40);
    assert(tcp_timeout(f, 250000000, 100) == 0);
    assert(tcp_interest(f) == 0);
    f->queued = 1;
    assert(tcp_interest(f) == POLLOUT);
    f->snd_una = 2;
    assert(tcp_interest(f) == (POLLIN | POLLOUT));
    f->queued = 0;
    assert(tcp_interest(f) == POLLIN);
    f->peer_win = 0;
    assert(tcp_interest(f) == 0);
    free(flows);
}

int main(int argc, char **argv)
{
    if (argc != 7) return 1;
    dns_server = inet_addr("1.1.1.1");
    struct sockaddr_in override = dns_resolver();
    assert(override.sin_family == AF_INET && override.sin_addr.s_addr == dns_server &&
           override.sin_port == htons(53));
    dns_server = 0;
    partial_ack(atoi(argv[1]));
    control = atoi(argv[2]);
    for (int i = 0; i < 4; i++) ports[i] = atoi(argv[i + 3]);
    int before = count();
    struct forward rule = {.fd = -1}, other = {.fd = -1};
    assert(nat_listen(&rule, 0, 0));
    assert(!nat_listen(&rule, 0, 22));
    assert(nat_listen(&rule, 0, 23));
    struct sockaddr_in addr;
    socklen_t len = sizeof addr;
    assert(!getsockname(rule.fd, (struct sockaddr *)&addr, &len));
    assert(addr.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && addr.sin_port);
    int reuse;
    len = sizeof reuse;
    assert(!getsockopt(rule.fd, SOL_SOCKET, SO_REUSEADDR, &reuse, &len) && reuse);
    assert(nat_listen(&other, ntohs(addr.sin_port), 23) && count() == before + 1);
    assert(write(control, &addr.sin_port, 2) == 2);
    return nat_loop(atoi(argv[1]), stop, &rule, 1, -1) || rule.fd != -1 || count() != before;
}
"""

PUBLIC = socket.inet_aton("93.184.216.34")
SECOND = socket.inet_aton("93.184.216.35")


def packet(data, sport=4000, dst=PUBLIC, port=7007, src=GIP, **kwargs):
    n = len(data) + 8
    body = pack("!HHHH", sport, port, n, 0) + data
    check = checksum(src + dst + pack("!HH", 17, n) + body)
    return ipv4(replace(body, 6, check if check != bytes(2) else b"\xff\xff"),
                src, dst, proto=17, **kwargs)


def segment(flags, seq=0xffffffff, ack=0, sport=4100, dst=PUBLIC, port=7009,
            opts=b"", data=b"", offset=None, reply=False, window=None, **kwargs):
    src = GIP
    if window is None:
        window = (0 if flags & 4 else 16384) if reply else 4096
    if reply:
        src, dst, sport, port = dst, src, port, sport
        kwargs.update(eth=GUEST + ROUTER, ident=0, ttl=64)
    if offset is None:
        offset = 5 + len(opts) // 4
    body = pack("!HHIIBBHHH", sport, port, seq, ack, offset << 4, flags,
                window, 0, 0) + opts + data
    check = checksum(src + dst + pack("!HH", 6, len(body)) + body)
    return ipv4(replace(body, 16, check), src, dst, proto=6, **kwargs)


def tcp(stack, guest, server, ctrl, tick, barrier, base):
    def expect(flags, seq=0, ack=0, **kwargs):
        assert guest.recv(2048) == segment(flags, seq, ack, reply=True, **kwargs)

    def start(sport=4100, opts=b"", isn=0xffffffff, initial=0xffffffff):
        guest.send(segment(2, initial, sport=sport, opts=opts))
        expect(18, isn, (initial + 1) & 0xffffffff, sport=sport, opts=bytes.fromhex("020405b4"))
        peer = stack.enter_context(server.accept()[0])
        peer.settimeout(3)
        return peer

    syn = segment(2)
    for bad in (syn[:-1], syn[:49], replace(syn, 50, bytes(2)), replace(syn, 24, bytes(2)),
                segment(2, offset=4), segment(2, offset=6), segment(2, offset=15),
                segment(2, ttl=0), segment(2, eth=BCAST + GUEST), segment(2, sport=0),
                segment(2, port=0), segment(2, length=39), segment(6), segment(4)):
        guest.send(bad)
    for opts in ("02040000", "02030000", "03010000", "01010102", "01020400"):
        guest.send(segment(2, opts=bytes.fromhex(opts)))
    barrier()
    assert not select([server], [], [], 0)[0]
    assert tick(126) == base
    guest.send(segment(16, ack=73))
    expect(4, 73)
    guest.send(segment(1, data=b"abc"))
    expect(20, ack=3)
    guest.send(segment(18, ack=99))
    expect(4, 99)
    guest.send(segment(2, port=7010, seq=100))
    expect(20, ack=101, port=7010)
    assert tick(126) == base

    peer = start()
    guest.send(syn)
    guest.send(segment(16, seq=0))
    guest.send(segment(4, seq=1))
    barrier()
    tick(136)
    barrier()
    assert tick(136) == base + 1
    assert not select([server, peer], [], [], 0)[0]
    guest.send(segment(4, seq=0))
    assert peer.recv(1) == b""
    assert tick(136) == base

    # The test ISN reflects the parsed MSS. Bad ACKs must leave the timer armed.
    small = start(opts=bytes.fromhex("0101020404b00000"), isn=1200)
    large = start(4101, bytes.fromhex("0204ffff"), 1460)
    guest.send(segment(16, seq=0, ack=1202))
    guest.send(segment(16, seq=0, ack=1200))
    guest.send(segment(16, seq=1, ack=1461, sport=4101))
    barrier()
    tick(136.249)
    barrier()
    tick(136.250)
    retries = {
        segment(18, isn, 0, sport=port, reply=True, opts=bytes.fromhex("020405b4"))
        for isn, port in [(1200, 4100), (1460, 4101)]}
    assert {guest.recv(2048) for _ in range(2)} == retries
    barrier()
    tick(145)
    assert {guest.recv(2048) for _ in range(2)} == retries
    assert tick(145) == base + 2
    tick(146)
    assert {guest.recv(2048) for _ in range(2)} == {
        segment(20, 1201, reply=True), segment(20, 1461, sport=4101, reply=True)}
    assert small.recv(1) == large.recv(1) == b""
    assert tick(147) == base
    guest.send(syn)  # Force synchronous connect failure.
    expect(20)
    assert tick(150) == base

    # Hide POLLOUT until the connection attempt expires.
    guest.send(syn)
    pending = stack.enter_context(server.accept()[0])
    pending.settimeout(3)
    barrier()
    tick(159)
    barrier()
    assert tick(159) == base + 1
    tick(160)
    expect(20)
    assert pending.recv(1) == b""
    assert tick(161) == base

    def read_exact(peer, size):
        data = bytearray()
        while len(data) < size:
            chunk = peer.recv(size - len(data))
            assert chunk
            data.extend(chunk)
        return bytes(data)

    # Carry data on the final ACK. Only the unseen suffix may cross wrap.
    peer = start(initial=0xfffffffa)
    for seq, data, nxt in [(0xfffffffb, b"abc", 0xfffffffe),
                           (0xfffffffb, b"ABC", 0xfffffffe),
                           (1, b"gap", 0xfffffffe),
                           (0xfffffffc, b"XXdef", 1),
                           (0xffffffff, b"efghi", 4)]:
        guest.send(segment(24, seq, data=data, opts=b"\x01" * 4))
        expect(16, ack=nxt)
    assert read_exact(peer, 9) == b"abcdefghi"
    guest.send(segment(4, 4))
    assert peer.recv(1) == b""
    assert tick(161) == base

    # Wrap host sequence numbers inside a segment. Neither invalid ACKs
    # nor partial ACKs release the outstanding segment for another read.
    peer = start(opts=pack("!BBH", 2, 4, 733), isn=0xfffffffc)
    guest.send(segment(16, 0, 0xfffffffd, window=0))
    barrier()
    peer.sendall(b"1234567890")
    for ack in (0xfffffffc, 0xfffffffe):
        guest.send(segment(16, 0, ack))
        barrier()
    guest.send(segment(16, 0, 0xfffffffd, window=5))
    expect(24, 0xfffffffd, data=b"12345")
    for ack in (3, 0xfffffffc):
        guest.send(segment(24, 0, ack, data=b"invalid"))
        barrier()
        assert not select([peer], [], [], 0)[0]
    for ack in (0xffffffff, 1):
        guest.send(segment(16, 0, ack))
        barrier()
    guest.send(segment(16, 0, 2, window=0))
    barrier()
    guest.send(segment(16, 0, 2))
    expect(24, 2, data=b"67890")
    guest.send(segment(16, 0, 7))
    peer.shutdown(socket.SHUT_WR)
    expect(17, 7)
    guest.send(segment(4, 0))
    barrier()
    assert tick(161) == base

    # Echo a nonperiodic byte stream over many MSS-sized segments. Compare
    # complete frames including checksums and allow short host reads.
    peer = start(opts=pack("!BBH", 2, 4, 1200), isn=1200)
    stream = b"".join(pack("!I", i) for i in range(20001))
    for pos in range(0, len(stream), 1460):
        chunk = stream[pos:pos + 1460]
        guest.send(segment(24, pos, 1201, data=chunk))
        expect(16, 1201, pos + len(chunk))
    received = read_exact(peer, len(stream))
    assert received == stream
    peer.sendall(received)
    echoed = bytearray()
    while len(echoed) < len(stream):
        frame = guest.recv(2048)
        data = frame[54:]
        assert 0 < len(data) <= 1200
        assert frame == segment(24, 1201 + len(echoed), len(stream), reply=True, data=data)
        echoed.extend(data)
        guest.send(segment(16, len(stream), 1201 + len(echoed)))
    assert echoed == stream
    barrier()
    peer.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, pack("ii", 1, 0))
    peer.close()
    expect(20, 1201 + len(stream), len(stream))
    assert tick(161) == base

    # Pause the host reader and force send backpressure independent of
    # kernel socket buffer sizes. Clip the last segment to available room.
    peer = start()
    guest.send(segment(16, 0))
    barrier()
    tick(162)
    for pos in range(0, 16385, 1024):
        data = stream[pos:pos + 1024] if pos != 15360 else stream[pos:pos + 1100]
        guest.send(segment(25 if pos == 15360 else 24, pos, data=data))
        nxt = min(16384, pos + len(data))
        expect(16, ack=nxt, window=16384 - nxt)
    assert not select([peer], [], [], 0)[0]
    tick(163)
    expect(16, ack=16384, window=317)
    expect(16, ack=16384)
    guest.send(segment(24, 16384, data=stream[16384:17408]))
    expect(16, ack=17408)
    assert read_exact(peer, 17408) == stream[:17408]
    barrier()
    tick(164)
    guest.send(segment(24, 17408, data=b"x"))
    expect(20, ack=17409)
    assert peer.recv(1) == b""
    # Fail the queued write on POLLOUT after acknowledging one byte.
    assert tick(164) == base
    peer = start()
    guest.send(segment(16, 0))
    barrier()
    tick(162)
    guest.send(segment(24, 0, data=b"x"))
    expect(16, ack=1, window=16383)
    tick(164)
    expect(20, ack=1)
    assert peer.recv(1) == b""
    assert tick(165) == base

    peer = start()
    guest.send(segment(16, 0))
    peer.sendall(stream[:600])
    expect(24, data=stream[:536])
    guest.send(segment(16, 0, 536))
    expect(24, 536, data=stream[536:600])
    guest.send(segment(4, 0))
    assert peer.recv(1) == b""
    assert tick(166) == base

    # Exercise fatal recv and HUP alone without relying on POLLERR.
    for fault in (166.100, 166.200):
        peer = start()
        guest.send(segment(16, 0))
        barrier()
        tick(fault)
        peer.sendall(b"x")
        if fault == 166.100:
            expect(20)
        else:
            expect(24, data=b"x")  # HUP alone still delivers readable data.
            guest.send(segment(4, 0))
            barrier()
        assert tick(fault) == base

    # Guest FIN with queued payload. Force EAGAIN until both sides close.
    for block, drain, persist in ((166.300, 166.301, False), (167, 168, True)):
        peer = start()
        guest.send(segment(16, 0))
        barrier()
        tick(block)
        guest.send(segment(17, 0, data=b"tail"))
        expect(16, ack=5, window=16380)
        assert not select([peer], [], [], 0)[0]
        peer.sendall(b"reply")
        expect(24, ack=5, data=b"reply", window=16380)
        peer.shutdown(socket.SHUT_WR)
        guest.send(segment(16, 5, 5))
        assert ctrl.recv(1) == b"E"  # NAT saw EOF while writes were still blocked.
        if persist:
            guest.send(segment(16, 5, 5, window=0))
        barrier()
        tick(drain)
        assert read_exact(peer, 4) == b"tail" and peer.recv(1) == b""
        if persist:
            expect(16, 4, 5, window=16380)  # Persist probe before POLLOUT.
            expect(16, 5, 5)  # Drain reopens our window, but FIN still needs credit.
            barrier()
            guest.send(segment(16, 5, 5, window=1))
        expect(17, 5, 5)
        guest.send(segment(16, 5, 6))
        barrier()
        assert tick(drain) == base
        guest.send(segment(16, 5, 6))
        expect(4, 6)

    # A gap cannot close the stream. Duplicate FIN consumes no extra byte.
    peer = start(initial=0xfffffffe)
    guest.send(segment(16))
    guest.send(segment(17, 1))
    expect(16, ack=0xffffffff)
    for _ in range(2):
        guest.send(segment(17))
        expect(16)
    assert peer.recv(1) == b""
    peer.sendall(b"remaining")
    expect(24, data=b"remaining")
    peer.close()
    barrier()
    tick(168.249)
    barrier()
    tick(168.250)
    expect(24, data=b"remaining")
    guest.send(segment(16, 0, 3))
    barrier()
    tick(168.500)
    expect(24, 3, data=b"aining")
    tick(168.999)
    barrier()
    tick(169)
    expect(24, 3, data=b"aining")
    guest.send(segment(16, 0, 9))
    expect(17, 9)
    tick(169.250)
    expect(17, 9)
    guest.send(segment(16, 0, 10))
    barrier()
    assert tick(169.500) == base

    # Host half-close, lost FIN, then more guest data after FIN_WAIT_2.
    peer = start()
    guest.send(segment(16, 0))
    peer.shutdown(socket.SHUT_WR)
    expect(17)
    tick(169.750)
    expect(17)
    guest.send(segment(16, 0, 1))
    barrier()
    tick(170)
    guest.send(segment(24, 0, 1, data=b"last"))
    expect(16, 1, 4)
    assert read_exact(peer, 4) == b"last"
    final = segment(17, 4, 1)
    guest.send(final)
    expect(16, 1, 5)
    assert peer.recv(1) == b""
    guest.send(segment(17, 3, 1))  # Wrong FIN end sequence in TIME_WAIT.
    barrier()
    guest.send(segment(4, 5))
    guest.send(syn)
    guest.send(segment(16, 5, 1))
    barrier()
    assert not select([server], [], [], 0)[0]
    tick(171)
    guest.send(final)
    expect(16, 1, 5)

    # Crossed FINs retain the local FIN until acknowledged.
    peer = start(4101)
    guest.send(segment(16, 0, sport=4101))
    peer.shutdown(socket.SHUT_WR)
    expect(17, sport=4101)
    guest.send(segment(17, 0, sport=4101))
    expect(16, 1, 1, sport=4101)
    assert peer.recv(1) == b""
    tick(171.250)
    expect(17, 0, 1, sport=4101)
    guest.send(segment(16, 1, 1, sport=4101))
    barrier()
    # Hold the final payload across TIME_WAIT (ACK 1) and CLOSING (ACK 0).
    for when, port, ack in ((172, 4102, 1), (173, 4103, 0)):
        before = tick(when - 0.001)
        peer = start(port)
        guest.send(segment(16, 0, sport=port))
        peer.shutdown(socket.SHUT_WR)
        expect(17, sport=port)
        tick(when)
        guest.send(segment(17, 0, ack, sport=port, data=b"end"))
        expect(16, 1, 4, sport=port, window=16381)
        barrier()
        assert not select([peer], [], [], 0)[0]
        assert tick(when) == before + 1
        tick(when + 0.001)
        expect(16, 1, 4, sport=port)
        assert read_exact(peer, 3) == b"end" and peer.recv(1) == b""
        if not ack:
            guest.send(segment(16, 4, 1, sport=port))
        barrier()
        assert tick(when + 0.001) == before

    tick(230.999)
    guest.send(syn)
    guest.send(segment(17, 0, 1, sport=4101))
    expect(16, 1, 1, sport=4101)
    barrier()
    tick(231)
    guest.send(final)
    expect(4, 1)
    tick(290.999)
    guest.send(segment(17, 0, 1, sport=4101))
    expect(4, 1, sport=4101)
    barrier()
    base -= 64  # All UDP mappings have expired.
    assert tick(291) == base

    peer = start()
    guest.send(segment(16, 0, window=0))
    peer.sendall(b"lost")
    barrier()
    tick(291.250)
    expect(16, 0xffffffff)
    guest.send(segment(16, 0))
    expect(24, data=b"lost")
    now = 291.250
    for delay in (0.250, 0.500, 1, 2, 4, 4):
        now += delay
        tick(now - 0.001)
        guest.send(segment(16, 0))  # Duplicate ACK must not defer retry.
        barrier()
        tick(now)
        expect(24, data=b"lost")
    tick(now + 3.999)
    barrier()
    tick(now + 4)
    expect(20, 4)
    assert peer.recv(1) == b""
    assert tick(310) == base

    peer = start()
    guest.send(segment(16, 0))
    barrier()
    tick(2109.999)
    guest.send(segment(24, 0, data=b"x"))
    expect(16, ack=1)
    assert peer.recv(1) == b"x"
    tick(3909.998)
    barrier()
    tick(3909.999)
    expect(20, ack=1)
    assert peer.recv(1) == b""
    assert tick(3910) == base

    # A persistent HUP without readable data or EOF must not spin.
    peer = start()
    guest.send(segment(16, 0))
    barrier()
    tick(3911)
    expect(20)
    assert peer.recv(1) == b""
    assert tick(3912) == base

    peer = start(opts=bytes.fromhex("020404b0"), isn=1200)
    alt = socket.inet_aton("93.184.216.35")
    guest.send(segment(2, dst=alt))
    expect(18, 0xffffffff, dst=alt, opts=bytes.fromhex("020405b4"))
    second = stack.enter_context(server.accept()[0])
    second.settimeout(3)
    guest.send(segment(16, seq=0, ack=1201))
    guest.send(segment(18, seq=0, dst=alt))
    barrier()
    tick(3922)
    expect(20, dst=alt)
    assert second.recv(1) == b""
    guest.send(segment(4, seq=0))
    assert peer.recv(1) == b""
    assert tick(3922) == base

    # Only host traffic refreshes this flow before its original idle deadline.
    peer = start()
    guest.send(segment(16, 0))
    barrier()
    tick(5721)
    peer.sendall(b"host")
    expect(24, data=b"host")
    tick(5722)
    expect(24, data=b"host")
    guest.send(segment(4, 0))
    assert peer.recv(1) == b""
    assert tick(5722) == base

    # Persist cannot exhaust retries, but a silent peer still expires.
    peer = start()
    guest.send(segment(16, 0, window=0))
    barrier()
    for delay in (0.250, 0.750, 1.750, 3.750, 7.750, 11.750, 15.750):
        tick(5722 + delay)
        expect(16, 0xffffffff)
    tick(7522)
    expect(20)
    assert peer.recv(1) == b""
    assert tick(7522) == base

    for i in range(64):
        start(4200 + i)
    guest.send(syn)
    barrier()
    assert not select([server], [], [], 0)[0]
    assert tick(7522) == base + 64


def recv_exact(peer, size):
    data = bytearray()
    while len(data) < size:
        part = peer.recv(size - len(data))
        assert part, "early TCP EOF"
        data.extend(part)
    return bytes(data)


def forward(stack, guest, tick, barrier, base, listener):
    def connect():
        return stack.enter_context(socket.create_connection(listener, timeout=3))

    # The existing outbound test left all 64 slots in SYN_RCVD.
    assert connect().recv(1) == b""
    barrier()
    assert tick(7522) == base + 64
    for i in range(64):
        guest.send(segment(4, 0, sport=4200 + i))
    barrier()
    assert tick(7522) == base

    def start():
        host = connect()
        syn = guest.recv(2048)
        port = unpack("!H", syn[34:36])[0]
        assert port >= 49152

        def wire(flags, seq=0, ack=1, **kwargs):
            return segment(flags, seq, ack, sport=22, dst=RIP, port=port, **kwargs)

        assert syn == wire(2, 0, 0, reply=True, opts=bytes.fromhex("020405b4"))
        return host, wire, syn

    refused, reset, first = start()
    slow, ignored, second = start()
    assert first != second
    guest.send(reset(20, ack=2))
    guest.send(reset(4))
    barrier()
    assert tick(7522) == base + 2
    guest.send(reset(20))
    assert refused.recv(1) == b""
    assert tick(7522.249) == base + 1
    barrier()
    tick(7522.250)
    assert guest.recv(2048) == second
    tick(7531.999)
    assert guest.recv(2048) == second
    tick(7532)
    assert guest.recv(2048) == ignored(20, 1, 0, reply=True)
    assert slow.recv(1) == b""
    assert tick(7532) == base

    host, wire, third = start()
    assert third != first
    banner = b"SSH-2.0-test\r\n"
    host.sendall(banner)
    for bad in (wire(16), wire(18, ack=0), wire(19), wire(18, data=b"x"),
                wire(18, opts=bytes.fromhex("02040000"))):
        guest.send(bad)
        barrier()
    guest.send(wire(18, 0xffffffff, opts=bytes.fromhex("02040100"), window=0))
    assert guest.recv(2048) == wire(16, 1, 0, reply=True)
    barrier()
    guest.send(wire(18, 0xffffffff, window=0))
    assert guest.recv(2048) == wire(16, 1, 0, reply=True)
    guest.send(wire(16, window=5))
    seq, ack = 0, 1
    for payload in (banner, bytes(range(256)) * 12):
        if payload != banner:
            host.sendall(payload)
        while payload:
            frame = guest.recv(2048)
            n = len(frame) - 54
            assert 0 < n <= (5 if ack == 1 else 256)
            assert frame == wire(24, ack, seq, data=payload[:n], reply=True)
            ack += n
            payload = payload[n:]
            guest.send(wire(16, seq, ack))
    for payload in (banner, bytes(1400), b"xyz" * 400):
        guest.send(wire(24, seq, ack, data=payload))
        seq += len(payload)
        assert guest.recv(2048) == wire(16, ack, seq, reply=True)
        assert recv_exact(host, len(payload)) == payload
    guest.send(wire(17, seq, ack))
    assert guest.recv(2048) == wire(16, ack, seq + 1, reply=True)
    assert host.recv(1) == b""
    host.shutdown(socket.SHUT_WR)
    assert guest.recv(2048) == wire(17, ack, seq + 1, reply=True)
    guest.send(wire(16, seq + 1, ack + 1))
    barrier()
    assert tick(7532) == base


DNS_REPLY_SIZE = 1400


def dns_tcp(stack, guest, server, ctrl, tick, barrier, base, query, reply):
    def wire(flags, seq=0, ack=0, **kwargs):
        return segment(flags, seq, ack, sport=4053, dst=RIP, port=53, **kwargs)

    def start():
        guest.send(wire(2, 0xffffffff))
        assert guest.recv(2048) == wire(18, 0xffffffff, reply=True, opts=bytes.fromhex("020405b4"))
        peer = stack.enter_context(server.accept()[0])
        peer.settimeout(3)
        guest.send(wire(16))
        return peer

    def closed(peer):
        assert peer.recv(1) == b""
        barrier()
        assert tick(now) == base

    request = pack("!H", len(query)) + query
    peer = start()
    guest.send(wire(24, data=request[:1]))
    assert guest.recv(2048) == wire(16, 0, 1, reply=True, window=16383)
    now = 7537
    tick(now)
    assert guest.recv(2048) == wire(20, 0, 1, reply=True)
    closed(peer)

    maximum = pack("!H", 16382)
    peer = start()
    guest.send(wire(24, data=maximum))
    assert guest.recv(2048) == wire(16, 0, 2, reply=True, window=16382)
    guest.send(wire(4, 2))
    closed(peer)

    for bad in (b"\0\0", pack("!H", 16), b"\xff\xff", replace(request, 6, b"\0\2"), request * 2):
        peer = start()
        guest.send(wire(24, data=bad))
        assert guest.recv(2048) == wire(20, 0, len(bad), reply=True)
        closed(peer)

    answer = pack("!H", len(reply)) + reply
    for case in ("second", "short", "qr", "count", "id", "question", "length",
                 "maximum", "excess", "valid"):
        peer = start()
        seq = 0
        for part in (request[:1], request[1:8], request[8:]):
            assert not select([peer], [], [], 0)[0]
            guest.send(wire(24, seq, data=part))
            seq += len(part)
            drained = range(1, seq + 1) if seq == len(request) else (0,)
            for n in drained:
                assert guest.recv(2048) == wire(16, 0, seq, reply=True, window=16384 - seq + n)
        sent = recv_exact(peer, seq)
        assert sent[:2] == request[:2] and sent[4:] == request[4:]
        response = replace(answer, 2, sent[2:4])
        if case == "maximum":
            now = 7537.1
            tick(now)
            peer.sendall(maximum)
            assert ctrl.recv(1) == b"P"
            barrier()
            guest.send(wire(4, seq))
            closed(peer)
            continue
        if case != "valid":
            if case == "second":
                guest.send(wire(24, seq, data=request))
                seq += len(request)
            elif case == "short":
                peer.sendall(pack("!H", len(query) - 1))
            elif case == "excess":
                now = 7537.2
                tick(now)
                peer.sendall(response + b"x")
            elif case == "qr":
                peer.sendall(replace(response, 4, b"\x01"))
            elif case == "count":
                peer.sendall(replace(response, 6, pack("!H", 2)))
            else:
                pos = {"id": 2, "question": 15, "length": 0}[case]
                peer.sendall(replace(response, pos, bytes([response[pos] ^ 0x80])))
            assert guest.recv(2048) == wire(20, 0, seq, reply=True), case
            closed(peer)
            continue
        now = 7537.3
        tick(now)
        peer.sendall(response[:1])
        barrier()
        peer.sendall(response[1:])
        ack = 0
        while ack < len(answer):
            frame = guest.recv(2048)
            n = len(frame) - 54
            assert 0 < n <= 536
            assert frame == wire(24, ack, seq, reply=True, data=answer[ack:ack + n])
            ack += n
            guest.send(wire(16, seq, ack))
        assert guest.recv(2048) == wire(17, ack, seq, reply=True)
        guest.send(wire(17, seq, ack + 1))
        assert guest.recv(2048) == wire(16, ack + 1, seq + 1, reply=True)
    barrier()
    assert tick(now) == base


def relay(stack, exe, guest, child, ctrl, command, a, b, server, refused):
    for s in guest, ctrl, a, b, server:
        s.settimeout(3)
    for s in a, b, server, refused:
        s.bind(("127.0.0.1", 0))
    server.listen()
    fds = child.fileno(), command.fileno()
    proc = Popen([exe, *map(str, fds), *(str(s.getsockname()[1]) for s in (a, b, server, refused))],
                 pass_fds=fds)

    def tick(t):
        ctrl.send(pack("=I", round(t * 1000)))
        return ctrl.recv(1)[0]

    def barrier():
        guest.send(ping)
        assert guest.recv(2048) == ipv4(echo(b"abc", 0), RIP, GIP, ttl=64, eth=GUEST + ROUTER)
        assert not select([a, b, guest], [], [], 0)[0]

    def outbound(server, data, *args):
        guest.send(packet(data, *args))
        received, addr = server.recvfrom(2048)
        assert received == data
        return addr

    def reverse(data, sport=4000, dst=PUBLIC, port=7007):
        return packet(data, port, GIP, sport, dst, ttl=64, eth=GUEST + ROUTER, ident=0)

    try:
        listener = ("127.0.0.1", unpack("!H", ctrl.recv(2))[0])
        base = tick(0)
        for ip in ("0.0.0.0", "0.1.2.3", "10.0.2.2", "10.255.1.1", "127.0.0.1",
                   "127.255.0.1", "172.16.0.1", "172.31.255.255", "192.168.1.2",
                   "169.254.1.1", "100.64.0.1", "100.127.255.255", "224.0.0.1",
                   "239.255.1.1", "240.1.2.3", "255.255.255.255", "192.0.2.1",
                   "198.18.1.1", "198.51.100.10", "203.0.113.1"):
            guest.send(packet(b"deny", dst=socket.inet_aton(ip)))
            guest.send(segment(2, dst=socket.inet_aton(ip)))
        good = packet(b"abc")
        unchecked = replace(good, 40, bytes(2))
        for bad in (replace(unchecked, 38, pack("!H", 10)), good[:-1], good[:-1] + b"x", packet(bytes(1473)), packet(b"", src=ZERO),
                    packet(b"", src=OTHER), packet(b"", flags=8192), packet(b"", ttl=0),
                    packet(b"", eth=BCAST + GUEST), replace(good, 6, ROUTER),
                    replace(good, 24, bytes(2)), replace(good, 38, bytes(2)),
                    replace(good, 38, b"\xff\xff"), packet(b"", 0), packet(b"", port=0)):
            guest.send(bad)
        barrier()
        assert tick(0) == base

        flows = [(a, b"abc", 4000, PUBLIC, 7007), (a, bytes(1472), 4001, PUBLIC, 7007),
                 (b, b"", 4000, PUBLIC, 7008), (a, b"xyz", 4000, SECOND, 7007)]
        peers = [outbound(*flow) for flow in flows]
        assert len(set(peers)) == 4
        b.sendto(b"forged", peers[0])
        a.sendto(bytes(1473), peers[0])
        for (endpoint, data, *_), addr in reversed(list(zip(flows, peers))):
            endpoint.sendto(data, addr)
        assert {guest.recv(2048) for _ in flows} == {reverse(*f[1:]) for f in flows}
        # Encode zero as all ones, then fold the carry from 0x1ffff twice.
        for data, check in ((bytes.fromhex("92f1"), 0xffff), (bytes.fromhex("92f2"), 0xfffe)):
            a.sendto(data, peers[0])
            reply = guest.recv(2048)
            assert reply[40:42] == pack("!H", check), data.hex()
            assert reply == reverse(data)
        assert tick(59) == base + 4
        # IPv4 UDP permits an omitted checksum. Refresh a second slot by reply only.
        guest.send(replace(packet(b"refresh"), 40, bytes(2)))
        assert a.recvfrom(2048) == (b"refresh", peers[0])
        a.sendto(b"inbound", peers[1])
        assert guest.recv(2048) == reverse(b"inbound", 4001)
        tick(60)
        barrier()
        assert tick(60) == base + 2
        tick(119)
        barrier()
        assert tick(119) == base

        first = outbound(a, b"first")
        for i in range(1, 64):
            outbound(a, bytes([i]), 4000 + i)
        guest.send(packet(b"overflow", 4064))
        barrier()
        assert tick(119) == base + 64
        assert outbound(a, b"reuse") == first

        def dns(data, sport=4053):
            guest.send(packet(data, sport, RIP, 53))

        def expect(data, sport=4053):
            assert guest.recv(2048) == reverse(data, sport, RIP, 53)

        def header(flags=0x100, answers=0, additional=0, tx=0x1234):
            return pack("!6H", tx, flags, 1, answers, 0, additional)

        def ask(query):
            dns(query)
            data, addr = a.recvfrom(2048)
            assert data[2:] == query[2:]
            return data[:2], addr

        local = b"\x07GaTeWaY\x05PiAnO\0"
        domain = b"\x03www\x07example\0"
        inet = pack("!HH", 1, 1)
        question = domain + inet
        rr = pack("!HHHIH", 0xc00c, 1, 1, 0, 4)
        query = header() + question
        dns(header() + local + inet)
        expect(header(0x8180, 1) + local + inet + rr + RIP)
        v6 = local + pack("!HH", 28, 1)
        dns(header() + v6)
        expect(header(0x8180) + v6)
        for bad in ([query[:i] for i in range(len(query))] +
                    [replace(query, i, pack("!H", val)) for i, val in
                     [(2, 0x8100), (2, 0x900), (4, 0), (4, 2), (6, 1), (8, 1), (10, 1)]] +
                    [header() + local + inet[:-1] + b"\x03",
                     header() + b"\xc0\x0c" + inet,
                     header() + bytes([192]) + bytes(193) + inet,
                     header() + b"\x40" + bytes(65) + inet,
                     header() + (b"\x3f" + bytes(63)) * 4 + b"\0" + inet]):
            dns(bad)
            barrier()
        assert tick(119) == base + 64

        tx, addr = ask(query)
        good = header(0x8180, 1) + question + rr + PUBLIC
        forged = tx + header(0x8183)[2:] + question
        b.sendto(forged, addr)
        a.sendto(bytes([tx[0] ^ 1]) + forged[1:], addr)
        a.sendto(replace(forged, 13, b"x"), addr)
        a.sendto(replace(forged, len(forged) - 3, b"\x1c"), addr)
        a.sendto(tx + query[2:], addr)
        a.sendto(tx + good[2:], addr)
        expect(good)
        tx, addr = ask(query)
        nx = header(0x8183) + question
        a.sendto(tx + nx[2:], addr)
        expect(nx)

        for advertised, length, truncated in [(0, 513, True), (600, 601, True),
                                              (4096, 1232, False), (4096, DNS_REPLY_SIZE, True)]:
            opt = pack("!BHHIH", 0, 41, advertised, 0, 0)
            tx, addr = ask(header(additional=1) + question + opt if advertised else query)
            padding = length - len(query) - 12
            reply = (header(0x8180, 1) + question +
                     pack("!HHHIH", 0xc00c, 65280, 1, 0, padding) + bytes(padding))
            a.sendto(tx + reply[2:], addr)
            expect(header(0x8380) + question if truncated else reply)

        # Saturate DNS independently of all 64 existing public UDP mappings.
        for i in range(32):
            dns(query, 5000 + i)
            assert a.recvfrom(2048)[0][2:] == query[2:]
        failure = header(0x8182) + question
        dns(query)
        expect(failure)
        tick(123)
        barrier()
        assert tick(123) == base + 96
        tick(124)
        assert {guest.recv(2048) for _ in range(32)} == {
            reverse(failure, 5000 + i, RIP, 53) for i in range(32)}
        assert tick(124) == base + 64
        assert outbound(a, b"reuse") == first
        tick(125)
        guest.send(segment(2, dst=RIP, port=53))
        assert guest.recv(2048) == segment(20, 0, dst=RIP, port=53, reply=True)
        dns(query)
        expect(failure)
        barrier()
        assert tick(125) == base + 64
        tick(126)
        tcp(stack, guest, server, ctrl, tick, barrier, base + 64)
        forward(stack, guest, tick, barrier, base, listener)
        dns_tcp(stack, guest, server, ctrl, tick, barrier, base, query, reply)
        tick(7538)
        ask(query)  # Stop with a pending request. Helper checks all fds on exit.
        ctrl.send(b"\xff")
        assert proc.wait(timeout=3) == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()



def fake_guest():
    import os
    import signal

    assert sys.argv[1] == "--net-fd" and sys.argv[3:5] == ["Image", "initrd"]
    fd = int(sys.argv[2])
    assert fd >= 3
    for other in (*range(3, 256), 300):
        if other != fd:
            try:
                os.fstat(other)
            except OSError:
                continue
            raise AssertionError(f"leaked fd {other}")
    guest = socket.socket(fileno=fd)
    assert guest.family == socket.AF_UNIX and guest.type == socket.SOCK_DGRAM
    guest.settimeout(3)
    supervised = {signal.SIGTERM, signal.SIGINT, signal.SIGCHLD}
    assert not supervised.intersection(signal.pthread_sigmask(signal.SIG_BLOCK, []))
    assert all(signal.getsignal(sig) != signal.SIG_IGN for sig in supervised)
    mode = sys.argv[5]
    if mode in ("wait", "fatal", "ignore", "wake"):
        if mode == "ignore":
            signal.signal(signal.SIGTERM, signal.SIG_IGN)
        signal.signal(signal.SIGINT, signal.SIG_DFL)
        print(os.getpid(), flush=True)
        signal.alarm(8)
        if mode != "wait":
            guest.send(b"ready")
        if mode == "wake":
            assert guest.recv(1) == b"x"
            sys.exit(7)
        signal.pause()
        raise AssertionError()
    if sys.argv[5] == "exit":
        sys.exit(7)
    for frame in (client(discover), client(request + address + b"\xff")):
        guest.send(frame)
        assert guest.recv(2048) == next(reply for q, r, reply in cases if q == frame and r == b"R")
    question = b"\x07gateway\x05piano\0" + pack("!HH", 1, 1)
    guest.send(packet(pack("!6H", 42, 256, 1, 0, 0, 0) + question, 4053, RIP, 53))
    assert guest.recv(2048)[42:] == (pack("!6H", 42, 0x8180, 1, 1, 0, 0) + question +
                                     pack("!HHHIH", 0xc00c, 1, 1, 0, 4) + RIP)
    with socket.socket(type=socket.SOCK_DGRAM) as udp, socket.socket() as tcp:
        for s in udp, tcp:
            s.settimeout(3)
            s.bind(("127.0.0.1", 0))
        guest.send(packet(b"request", port=udp.getsockname()[1]))
        data, addr = udp.recvfrom(2048)
        assert data == b"request"
        udp.sendto(b"response", addr)
        assert guest.recv(2048)[42:] == b"response"
        tcp.listen()
        port = tcp.getsockname()[1]
        guest.send(segment(2, port=port))
        peer, _ = tcp.accept()
        with peer:
            peer.settimeout(3)
            syn = guest.recv(2048)
            assert syn[47] == 18
            ack = (unpack("!I", syn[38:42])[0] + 1) & 0xffffffff
            guest.send(segment(16, 0, ack, port=port))
            guest.send(segment(24, 0, ack, port=port, data=b"test"))
            assert peer.recv(4, socket.MSG_WAITALL) == b"test"
            assert guest.recv(2048)[47] == 16
            for host, target in zip(sys.argv[5:], (22, 23)):
                with socket.create_connection(("127.0.0.1", int(host)), timeout=3) as ssh:
                    syn = guest.recv(2048)
                    port, dst, seq = unpack("!HHI", syn[34:42])
                    assert syn[47] == 2 and dst == target and syn[26:30] == RIP
                    ack = (seq + 1) & 0xffffffff
                    guest.send(segment(18, 0xffffffff, ack, target, RIP, port))
                    assert guest.recv(2048)[47] == 16
                    guest.send(segment(24, 0, ack, target, RIP, port, data=b"SSH"))
                    assert ssh.recv(3, socket.MSG_WAITALL) == b"SSH"
                    assert guest.recv(2048)[47] == 16
                    guest.send(segment(4, 3, sport=target, dst=RIP, port=port))
                    # Let the relay consume RST before host close can generate FIN.
                    assert not ssh.recv(1)


if sys.argv[1:2] == ["--net-fd"]:
    fake_guest()
    sys.exit(0)

codec()
with TemporaryDirectory() as tmp, ExitStack() as stack:
    exe = Path(tmp) / "loop"
    fixture = LOOP.replace("PARTIAL_ACK", ",".join(map(str, segment(16, 0))))
    fixture = fixture.replace("EXCESS_SIZE", str(2 + DNS_REPLY_SIZE + 1))
    run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all", "-DNAT_TEST", "-Dbind=test_bind", "-Dsend=test_send", "-Drecv=test_recv",
         "-Dpoll=test_poll", "-Dconnect=test_connect", "-Dclock_gettime=test_clock", "-I", src,
         *(src / name for name in ("frame.c", "dhcp.c", "nat.c", "udp.c", "dns.c", "tcp.c")),
         "-x", "c", "-", "-o", exe], input=fixture.encode(), check=True)
    sockets = [*socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM),
               *socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM),
               *(socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(2)),
               socket.socket(), socket.socket()]
    relay(stack, exe, *(stack.enter_context(s) for s in sockets))
print("gh-nat passed connected UDP relay, filtering, expiry, capacity and teardown")
print("gh-nat passed DNS local records, relay, filtering, truncation and expiry")
print("gh-nat passed TCP handshake, refusal, reset, filtering, expiry and capacity")
print("gh-nat passed TCP streams, wrap, overlap, ACK bounds, flow control and abort")
print("gh-nat passed TCP retransmission, persist, FIN, TIME_WAIT and idle expiry")
print("gh-nat passed loopback forwarding and framed TCP DNS fallback")

# Preserve production filtering and redirect only the final host connect offline.
REDIRECT = r"""
#include <arpa/inet.h>
#include <assert.h>
int __real_connect(int, const struct sockaddr *, socklen_t);
int __wrap_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    assert(len == sizeof(struct sockaddr_in));
    struct sockaddr_in peer = *(const struct sockaddr_in *)addr;
    assert(peer.sin_addr.s_addr == inet_addr("93.184.216.34"));
    peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return __real_connect(fd, (struct sockaddr *)&peer, len);
}

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

static int interrupted;
pid_t __real_waitpid(pid_t, int *, int);
pid_t __wrap_waitpid(pid_t pid, int *status, int options)
{
    if (interrupted) {
        interrupted = 0;
        errno = EINTR;
        return -1;
    }
    pid_t result = __real_waitpid(pid, status, options);
    if (result > 0 && getenv("NAT_NO_CHILD")) {
        errno = ECHILD;
        return -1;
    }
    return result;
}

int __real_poll(struct pollfd *, nfds_t, int);
int __wrap_poll(struct pollfd *p, nfds_t n, int timeout)
{
    const char *mode = getenv("NAT_FAULT");
    if (!mode) return __real_poll(p, n, timeout);
    char buf[5];
    assert(__real_poll(p, 1, 4000) == 1);
    assert(recv(p->fd, buf, sizeof buf, 0) == 5 && !memcmp(buf, "ready", 5));
    if (!strcmp(mode, "wake")) {
        // Release guest only after stopped(). Neither EINTR nor a timer
        // may substitute for a byte on the SIGCHLD pipe.
        assert(send(p->fd, "x", 1, 0) == 1);
        int rc;
        do rc = __real_poll(p + n - 1, 1, 3000); while (rc < 0 && errno == EINTR);
        assert(rc == 1 && (p[n - 1].revents & POLLIN));
        return rc;
    }
    interrupted = 1;
    errno = ENOMEM;
    return -1;
}
"""


def launcher(tmp):
    import os
    import signal
    from subprocess import PIPE

    exe = tmp / "gh-nat"
    child = tmp / "guest"
    child.write_text(f'#!{sys.executable} -B\n' + Path(__file__).read_text())
    child.chmod(0o755)
    build = ["make", "-B", "-f", src / "nat.mk", "CFLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all"]
    run(build, cwd=tmp, check=True)
    cmd = ["--", child, "Image", "initrd"]
    bad = [(b"expected --", args) for args in ([], ["--"], ["--", ""], [child])]
    bad.extend([(b"child --net-fd", [*cmd, "--net-fd", "9"]),
                (b"child --net-fd", [*cmd, "--net-fd=9"]),
                (b"--dns", ["--dns", "invalid", *cmd]),
                (b"--dns", ["--dns", "0.0.0.0", *cmd]),
                (b"--dns", ["--dns", "1.1.1.1", "--dns", "8.8.8.8", *cmd]),
                (b"duplicate", ["--forward", "2222:22", "--forward", "2222:23", *cmd]),
                (b"16 --forward", [arg for i in range(17) for arg in ("--forward", f"{3000+i}:22")] + cmd)])
    bad.extend((b"host:guest", ["--forward", value, *cmd]) for value in
               ("0:22", "65536:22", "1:0", "1:65536", "a:22", "22:x", ":22", "22:", "22",
                " 22:1", "+1:1", "-1:22", "1:22:", "0.0.0.0:2222:22", "9999999999999999:1"))
    for reason, args in bad:
        result = run([exe, *args], stderr=PIPE, timeout=5)
        assert result.returncode == 2 and b"Usage: gh-nat" in result.stderr, args
        assert reason in result.stderr.splitlines()[0], args
    # Set up inheritable descriptors in a separate process, after Popen closes extras.
    inherit = """
import os, sys
with open(os.devnull) as null:
    for fd in (9, 300):
        os.dup2(null.fileno(), fd)
    os.execv(sys.argv[1], sys.argv[1:])
"""
    assert run([sys.executable, "-B", "-c", inherit, exe, *cmd, "exit"], timeout=5).returncode == 7
    assert run([exe, "--", tmp / "missing"], stderr=PIPE, timeout=5).returncode == 127
    with socket.socket() as a, socket.socket() as b:
        for s in a, b:
            s.bind(("127.0.0.1", 0))
        x, y = (str(s.getsockname()[1]) for s in (a, b))
        flags = ["--forward", x + ":22", "--forward", y + ":23"]
        assert run([exe, *flags, *cmd, "exit"], stderr=PIPE, timeout=5).returncode == 1
    def block():
        signals = (signal.SIGTERM, signal.SIGINT, signal.SIGCHLD)
        signal.pthread_sigmask(signal.SIG_BLOCK, signals)
        for sig in signals:
            signal.signal(sig, signal.SIG_IGN)

    for sig in signal.SIGTERM, signal.SIGINT:
        with Popen([exe, *flags, *cmd, "wait"], stdout=PIPE, preexec_fn=block) as proc:
            try:
                assert select([proc.stdout], [], [], 5)[0]
                pid = int(proc.stdout.readline())
                parent = Path(f"/proc/{proc.pid}")
                if parent.exists():
                    mask = int((parent / "status").read_text().split("SigCgt:")[1].split()[0], 16)
                    assert mask & (1 << (signal.SIGCHLD - 1))
                    fds = list((parent / "fd").iterdir())
                    assert len(fds) == 8
                    for f in fds:
                        if int(f.name) > 2:
                            info = (parent / "fdinfo" / f.name).read_text()
                            flags_fd = int(info.split("flags:")[1].split()[0], 8)
                            assert flags_fd & os.O_NONBLOCK and flags_fd & os.O_CLOEXEC
                proc.send_signal(sig)
                assert proc.wait(timeout=5) == 128 + sig
                assert not Path(f"/proc/{pid}").exists()
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=10)
    (tmp / "redirect.c").write_text(REDIRECT)
    run([*build, "LDFLAGS=redirect.c -Wl,--wrap=connect,--wrap=poll,--wrap=waitpid"], cwd=tmp, check=True)
    result = run([exe, *cmd, "exit"], stderr=PIPE, env=dict(os.environ, NAT_NO_CHILD="1"), timeout=5)
    assert result.returncode == 1 and b"waitpid" in result.stderr
    for mode, expected in (("wake", 7), ("fatal", 143), ("ignore", 137)):
        with Popen([exe, *cmd, mode], stdout=PIPE, env=dict(os.environ, NAT_FAULT=mode)) as proc:
            try:
                assert select([proc.stdout], [], [], 5)[0]
                pid = int(proc.stdout.readline())
                assert proc.wait(timeout=5) == expected, mode
                assert not Path(f"/proc/{pid}").exists(), mode
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
    run([exe, *flags, "--dns", "1.1.1.1", *cmd, x, y], timeout=10, check=True)


with TemporaryDirectory() as tmp:
    launcher(Path(tmp))
print("gh-nat passed CLI, descriptor inheritance, child lifetime and guest networking")
