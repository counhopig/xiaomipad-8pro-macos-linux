// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synchronous disk in slot 1.
#define BLOCK_BASE (GUEST_VIRTIO + 0x1000)
enum { SECTOR = 512, BLK_RO = 1 << 5, BLK_FLUSH = 1 << 9 };
enum { BLK_LIMITS = (1 << 1) | (1 << 2) }; // SIZE_MAX and SEG_MAX
// Allow the Linux 7.4 default request cap in one segment. A full chain still fits used.len.
static struct {
    uint64_t sectors;
    uint32_t size_max, seg_max;
} block_config = {0, 4 << 20, VQ_ENTRIES - 2};
static bool writable;

static void bad_ring(const char *reason, unsigned count, unsigned flags)
{
    char line[128];
    int n = snprintf(line, sizeof line, "gh-linux: virtio-blk %s desc=%u flags=%#x\n", reason, count, flags);
    if (n > 0 && (size_t)n < sizeof line) diagnostic(line, (size_t)n);
}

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

// Stage at most one MiB at a time, carrying the cursor across chunk boundaries.
static bool transfer_chain(bool out, const struct buffer *b, uint32_t bytes, off_t offset)
{
    static uint8_t data[1 << 20];
    uint32_t pos = 0;
    while (bytes) {
        uint32_t chunk = bytes < sizeof data ? bytes : sizeof data;
        if (!out && !transfer_disk(false, data, chunk, offset)) return false;
        for (uint32_t i = 0; i < chunk;) {
            uint32_t part = b->bytes - pos < chunk - i ? b->bytes - pos : chunk - i;
            if (out) memcpy(data + i, b->at + pos, part);
            else memcpy(b->at + pos, data + i, part);
            i += part;
            pos += part;
            if (pos == b->bytes) { ++b; pos = 0; }
        }
        if (out && !transfer_disk(true, data, chunk, offset)) return false;
        bytes -= chunk;
        offset += chunk;
    }
    return true;
}

// Return zero only for malformed chains. Validate the entire chain before I/O.
static uint32_t block_request(const struct buffer *b, unsigned n, uint64_t accepted)
{
    enum { IN = 0, OUT = 1, FLUSH = 4, GET_ID = 8, OK = 0, IOERR = 1, UNSUPP = 2 };
    static const uint8_t id[20] = "piano-gh-linux";
    if (!n) return 0; // virtio_take never dispatches an empty chain
    const uint32_t type = b[0].bytes >= 4 && !b[0].write ? (uint32_t)load(b[0].at, 4) : UINT32_MAX;
    const struct buffer status = b[n - 1];
    const char *reason = NULL;
    uint64_t bytes = 0;
    for (unsigned i = 1; i + 1 < n; ++i) {
        bytes += b[i].bytes;
        if ((type == IN || type == OUT || type == GET_ID) &&
            (!b[i].bytes || b[i].bytes > block_config.size_max)) reason = "segment size";
        if ((type == OUT && b[i].write) || ((type == IN || type == GET_ID) && !b[i].write))
            reason = "data direction";
    }
    if (n < 2 || b[0].write || b[0].bytes != 16) reason = "header";
    else if (!status.write || status.bytes != 1) reason = "status";
    if (reason) {
        char line[160];
        int len = snprintf(line, sizeof line, "gh-linux: virtio-blk %s desc=%u total_bytes=%llu type=%#x\n",
                           reason, n, (unsigned long long)bytes, type);
        if (len > 0 && (size_t)len < sizeof line) diagnostic(line, (size_t)len);
        return 0;
    }
    const uint64_t sector = load(b[0].at + 8, 8);
    const uint64_t sectors = block_config.sectors;
    uint32_t written = 1;
    uint8_t result = UNSUPP;
    if (type == IN || (type == OUT && writable)) {
        result = IOERR;
        if (bytes && !(bytes % SECTOR) && sector < sectors && bytes / SECTOR <= sectors - sector) {
            if (transfer_chain(type == OUT, b + 1, (uint32_t)bytes, (off_t)(sector * SECTOR))) {
                // Without negotiated FLUSH, OUT must be stable at completion.
                result = type == IN || (accepted & BLK_FLUSH) || sync_disk() ? OK : IOERR;
            }
        }
        if (type == IN) {
            // The used prefix must cover all writable data before the trailing status.
            if (result != OK)
                for (unsigned i = 1; i + 1 < n; ++i) memset(b[i].at, 0, b[i].bytes);
            written += (uint32_t)bytes;
        }
    } else if (type == FLUSH && writable) {
        result = !bytes && !sector && sync_disk() ? OK : IOERR;
    } else if (type == GET_ID) {
        written += virtio_fill(b + 1, n - 2, id, sizeof id);
        result = bytes >= sizeof id ? OK : IOERR;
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
    .type = VIRTIO_BLOCK, .queues = 1, .features = BLK_LIMITS | BLK_RO,
    .bad_ring = bad_ring,
    .config = (const uint8_t *)&block_config, .config_bytes = sizeof block_config,
    .notify = block_notify, .interrupt = block_interrupt
};

static int access_block(struct Sm8750GunyahEvent *e)
{
    uint32_t at = (uint32_t)(e->address - BLOCK_BASE);
    if (e->width != 4 || (at & 3)) return 0;
    pthread_mutex_lock(&lock);
    if (e->event == kSm8750GunyahEventRead) {
        e->value = virtio_read(&block, at, 4);
    } else if (e->event == kSm8750GunyahEventWrite) {
        virtio_write(&block, at, (uint32_t)e->value);
        e->value = 0;
    } else failed = 1;
    pthread_mutex_unlock(&lock);
    return !failed;
}
