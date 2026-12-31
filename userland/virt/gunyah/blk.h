// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single vCPU, synchronous disk in slot 1.
#define BLOCK_BASE (GUEST_VIRTIO + 0x1000)
enum { SECTOR = 512, BLK_RO = 1 << 5, BLK_FLUSH = 1 << 9 };
static bool writable;

static bool sync_disk(void)
{
    while (fsync(disk) < 0)
        if (errno != EINTR) return false;
    return true;
}

static void block_interrupt(struct device *d)
{
    (void)d;
    if (check("Ring", gh_ring(client, GUEST_BELL + 1))) failed = 1;
}

static bool transfer_disk(bool out, uint8_t *data, size_t bytes, off_t offset)
{
    while (bytes) {
        ssize_t n = out ? pwrite(disk, data, bytes, offset) : pread(disk, data, bytes, offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n;
        offset += n;
        bytes -= (size_t)n;
    }
    return true;
}

// Return zero for malformed chains. Never publish a partial read on I/O error.
static uint32_t block_request(const struct buffer *b, unsigned n, uint64_t accepted)
{
    enum { IN = 0, OUT = 1, FLUSH = 4, GET_ID = 8, OK = 0, IOERR = 1, UNSUPP = 2 };
    static const uint8_t id[20] = "piano-gh-linux";
    static uint8_t data[1 << 20];
    if (n < 2 || b[0].write || b[0].bytes != 16) return 0;
    const struct buffer status = b[n - 1];
    if (!status.write || status.bytes != 1) return 0;
    const uint32_t type = (uint32_t)load(b[0].at, 4);
    const uint64_t sector = load(b[0].at + 8, 8);
    uint32_t bytes = 0;
    for (unsigned i = 1; i < n - 1; ++i) {
        if (!b[i].bytes || b[i].bytes > sizeof data - bytes ||
            (type == OUT && b[i].write) || ((type == IN || type == GET_ID) && !b[i].write))
            return 0;
        bytes += b[i].bytes;
    }
    uint32_t written = 1;
    uint8_t result = UNSUPP;
    if (type == IN || (type == OUT && writable)) {
        result = IOERR;
        if (bytes && !(bytes % SECTOR) && sector < sectors && bytes / SECTOR <= sectors - sector) {
            if (type == OUT) {
                uint8_t *dst = data;
                for (unsigned i = 1; i < n - 1; ++i) {
                    memcpy(dst, b[i].at, b[i].bytes);
                    dst += b[i].bytes;
                }
            }
            if (transfer_disk(type == OUT, data, bytes, (off_t)(sector * SECTOR))) {
                if (type == IN) written += virtio_fill(b + 1, n - 2, data, bytes);
                // Without negotiated FLUSH, OUT must be stable at completion.
                result = type == IN || (accepted & BLK_FLUSH) || sync_disk() ? OK : IOERR;
            }
        }
    } else if (type == FLUSH && writable) {
        result = n == 2 && !sector && sync_disk() ? OK : IOERR;
    } else if (type == GET_ID && !writable) {
        if (bytes < sizeof id) return 0;
        written += virtio_fill(b + 1, n - 2, id, sizeof id);
        result = OK;
    }
    *status.at = result;
    return written;
}

static void block_notify(struct device *d, unsigned index)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    unsigned n;
    if (!(d->status & VIRTIO_FEATURES_OK)) return;
    while (!failed && (n = virtio_take(d, index, b, &head))) {
        uint32_t written = block_request(b, n, d->accepted);
        if (!written) return virtio_broken(d);
        virtio_give(d, index, head, written);
        virtio_used(d, index);
    }
}

static struct device block = {
    .type = VIRTIO_BLOCK, .queues = 1, .features = BLK_RO,
    .config = (const uint8_t *)&sectors, .config_bytes = sizeof sectors,
    .notify = block_notify, .interrupt = block_interrupt
};

static int access_block(struct Sm8750GunyahEvent *e)
{
    uint32_t at = (uint32_t)(e->address - BLOCK_BASE);
    if (e->width != 4 || (at & 3)) return 0;
    if (e->event == kSm8750GunyahEventRead) {
        e->value = virtio_read(&block, at, 4);
    } else if (e->event == kSm8750GunyahEventWrite) {
        // Console RX may target the same guest pages as a disk queue.
        pthread_mutex_lock(&lock);
        virtio_write(&block, at, (uint32_t)e->value);
        pthread_mutex_unlock(&lock);
        e->value = 0;
    } else return 0;
    return !failed;
}
