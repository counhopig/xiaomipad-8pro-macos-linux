// SPDX-License-Identifier: BSD-2-Clause-Patent
// Virtio 1.2 section 5.1. One Ethernet frame per Unix datagram, no FCS.
#include <limits.h>
#include <sys/socket.h>

#define NET_BASE (GUEST_VIRTIO + 0x2000)
enum { NET_HEADER = 12, ETH_MIN = 14, ETH_MAX = 1500 + ETH_MIN };

static int net_endpoint(const char *s)
{
    int fd = 0, type;
    for (; *s; ++s) {
        int digit = *s - '0';
        if (digit < 0 || digit > 9 || fd > (INT_MAX - digit) / 10)
            return !report("--net-fd expects a decimal descriptor >= 3", EINVAL);
        fd = fd * 10 + digit;
    }
    struct sockaddr_storage peer;
    socklen_t len = sizeof type, size = sizeof peer;
    if (fd < 3 || getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) || type != SOCK_DGRAM ||
        getpeername(fd, (struct sockaddr *)&peer, &size) || peer.ss_family != AF_UNIX)
        return !report("--net-fd requires a connected Unix datagram socket >= 3", EINVAL);
    net_fd = fd;
    return 1;
}

static void net_interrupt(struct device *d)
{
    (void)d;
    if (check("Ring net", gh_ring(client, GUEST_BELL + 2))) failed = 1;
}

static void net_notify(struct device *d, unsigned index)
{
    if (!index || !(d->status & VIRTIO_FEATURES_OK)) return;
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    unsigned n;
    while (!failed && (n = virtio_take(d, 1, b, &head))) {
        uint8_t packet[NET_HEADER + ETH_MAX];
        uint64_t total = 0;
        for (unsigned i = 0; i < n; ++i) {
            if (b[i].write) return virtio_broken(d);
            total += b[i].bytes;
        }
        if (total >= NET_HEADER + ETH_MIN && total <= sizeof packet) {
            size_t pos = 0;
            for (unsigned i = 0; i < n; ++i) {
                memcpy(packet + pos, b[i].at, b[i].bytes);
                pos += b[i].bytes;
            }
            // No checksum or segmentation offload was offered.
            if (!packet[0] && !packet[1]) {
                ssize_t sent;
                do {
                    sent = send(net_fd, packet + NET_HEADER, pos - NET_HEADER, MSG_DONTWAIT);
                } while (sent < 0 && errno == EINTR);
                if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != ENOBUFS && errno != EMSGSIZE)
                    failed = report("net send", errno);
            }
        }
        virtio_give(d, 1, head, 0);
        virtio_used(d, 1);
    }
}

static const uint8_t net_config[] = {2, 0, 0, 0, 0, 3, 1, 0}; // MAC, LINK_UP
static struct device net = {
    .type = VIRTIO_NET, .queues = 2, .features = (1u << 5) | (1u << 16), // MAC, STATUS
    .config = net_config, .config_bytes = sizeof net_config,
    .notify = net_notify, .interrupt = net_interrupt
};

static int access_net(struct Sm8750GunyahEvent *e)
{
    uint32_t at = (uint32_t)(e->address - NET_BASE);
    if (e->event == kSm8750GunyahEventRead && at >= 0x100) {
        if (e->width != 1 && e->width != 2 && e->width != 4) return 0;
    } else if (e->width != 4 || (at & 3)) return 0;
    pthread_mutex_lock(&lock);
    if (e->event == kSm8750GunyahEventRead) {
        e->value = virtio_read(&net, at, e->width);
    } else if (e->event == kSm8750GunyahEventWrite) {
        virtio_write(&net, at, (uint32_t)e->value);
        e->value = 0;
    } else failed = 1;
    pthread_mutex_unlock(&lock);
    return !failed;
}

static void net_deliver(const uint8_t *packet, uint32_t bytes)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    if (!(net.status & VIRTIO_FEATURES_OK)) return;
    unsigned n = virtio_take(&net, 0, b, &head);
    if (!n) return;
    uint64_t space = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (!b[i].write) return virtio_broken(&net);
        space += b[i].bytes;
    }
    if (space < bytes) return virtio_broken(&net);
    virtio_give(&net, 0, head, virtio_fill(b, n, packet, bytes));
    virtio_used(&net, 0);
}

static void *net_receive(void *unused)
{
    (void)unused;
    struct pollfd fds[] = {{net_fd, POLLIN, 0}, {wakeup[0], POLLIN, 0}};
    // v1 num_buffers = 1. One extra byte detects truncated datagrams.
    uint8_t packet[NET_HEADER + ETH_MAX + 1] = {[10] = 1};
    int stalled = 0;
    while (!failed) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[1].revents) return NULL;
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            errno = EIO;
            break;
        }
        ssize_t n = recv(net_fd, packet + NET_HEADER, ETH_MAX + 1, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) break;
        // SHUT_RD can leave POLLIN asserted forever. Retry once immediately,
        // then wait on the Stop pipe alone so cancellation still wakes us.
        if (n <= 0) {
            if (stalled) {
                int ready = poll(&fds[1], 1, 25);
                if (ready > 0) return NULL;
                if (ready < 0 && errno != EINTR) break;
            }
            stalled = 1;
            continue;
        }
        stalled = 0;
        if (n < ETH_MIN || n > ETH_MAX) continue;
        pthread_mutex_lock(&lock);
        net_deliver(packet, NET_HEADER + (uint32_t)n);
        pthread_mutex_unlock(&lock);
    }
    if (!failed) report("net receive", errno);
    failed = 1;
    kill(getpid(), SIGTERM);
    return NULL;
}
