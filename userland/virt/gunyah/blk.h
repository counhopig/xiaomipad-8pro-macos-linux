// SPDX-License-Identifier: BSD-2-Clause-Patent
// The MMIO page and doorbell share the same GuestTree slot.
struct block_route {
    unsigned slot;
    uint8_t id[20];
    struct gh_blk *disk;
};
enum { SECTOR = 512, BLK_RO = 1 << 5, BLK_FLUSH = 1 << 9 };
enum { BLK_LIMITS = (1 << 1) | (1 << 2) }; // SIZE_MAX and SEG_MAX

struct gh_blk {
    struct device dev;   // First member so notify can recover the owning disk.
    const struct block_route *route;
    int fd;
    bool writable;
    struct {
        uint64_t sectors;    // Zero while detached.
        uint32_t size_max, seg_max;
    } config;
    uint8_t data[1 << 20];
};

static void bad_ring(const char *reason, unsigned count, unsigned flags)
{
    char line[128];
    int n = snprintf(line, sizeof line, "gh-linux: virtio-blk %s desc=%u flags=%#x\n", reason, count, flags);
    if (n > 0 && (size_t)n < sizeof line) diagnostic(line, (size_t)n);
}

static bool sync_disk(const struct gh_blk *blk)
{
    while (fsync(blk->fd) < 0)
        if (errno != EINTR) return false;
    return true;
}

static void block_interrupt(struct device *d)
{
    const struct gh_blk *blk = (struct gh_blk *)d;
    if (check("Ring", gh_ring(client, GUEST_BELL + blk->route->slot))) failed = 1;
}

static bool transfer_disk(struct gh_blk *blk, bool out, size_t bytes, off_t offset)
{
    uint8_t *data = blk->data;
    while (bytes) {
        ssize_t n = out ? pwrite(blk->fd, data, bytes, offset) :
                          pread(blk->fd, data, bytes, offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n;
        offset += n;
        bytes -= (size_t)n;
    }
    return true;
}

// Stage at most one MiB at a time, carrying the cursor across chunk boundaries.
static bool transfer_chain(struct gh_blk *blk, bool out, const struct buffer *b, uint32_t bytes, off_t offset)
{
    uint8_t *data = blk->data;
    uint32_t pos = 0;
    while (bytes) {
        uint32_t chunk = bytes < sizeof blk->data ? bytes : sizeof blk->data;
        if (!out && !transfer_disk(blk, false, chunk, offset)) return false;
        for (uint32_t i = 0; i < chunk;) {
            uint32_t part = b->bytes - pos < chunk - i ? b->bytes - pos : chunk - i;
            if (out) memcpy(data + i, b->at + pos, part);
            else memcpy(b->at + pos, data + i, part);
            i += part;
            pos += part;
            if (pos == b->bytes) { ++b; pos = 0; }
        }
        if (out && !transfer_disk(blk, true, chunk, offset)) return false;
        bytes -= chunk;
        offset += chunk;
    }
    return true;
}

// Return zero only for malformed chains. Validate the entire chain before I/O.
static uint32_t block_request(struct gh_blk *blk, const struct buffer *b, unsigned n)
{
    enum { IN = 0, OUT = 1, FLUSH = 4, GET_ID = 8, OK = 0, IOERR = 1, UNSUPP = 2 };
    if (!n) return 0; // virtio_take never dispatches an empty chain
    const uint32_t type = b[0].bytes >= 4 && !b[0].write ? (uint32_t)load(b[0].at, 4) : UINT32_MAX;
    const struct buffer status = b[n - 1];
    const char *reason = NULL;
    uint64_t bytes = 0;
    for (unsigned i = 1; i + 1 < n; ++i) {
        bytes += b[i].bytes;
        if ((type == IN || type == OUT || type == GET_ID) &&
            (!b[i].bytes || b[i].bytes > blk->config.size_max)) reason = "segment size";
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
    const uint64_t sectors = blk->config.sectors;
    uint32_t written = 1;
    uint8_t result = UNSUPP;
    if (type == IN || (type == OUT && blk->writable)) {
        result = IOERR;
        if (bytes && !(bytes % SECTOR) && sector < sectors && bytes / SECTOR <= sectors - sector) {
            if (transfer_chain(blk, type == OUT, b + 1, (uint32_t)bytes, (off_t)(sector * SECTOR))) {
                // Without negotiated FLUSH, OUT must be stable at completion.
                result = type == IN || (blk->dev.accepted & BLK_FLUSH) || sync_disk(blk) ? OK : IOERR;
            }
        }
        if (type == IN) {
            // The used prefix must cover all writable data before the trailing status.
            if (result != OK)
                for (unsigned i = 1; i + 1 < n; ++i) memset(b[i].at, 0, b[i].bytes);
            written += (uint32_t)bytes;
        }
    } else if (type == FLUSH && blk->writable) {
        result = !bytes && !sector && sync_disk(blk) ? OK : IOERR;
    } else if (type == GET_ID) {
        written += virtio_fill(b + 1, n - 2, blk->route->id, sizeof blk->route->id);
        result = bytes >= sizeof blk->route->id ? OK : IOERR;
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
        uint32_t written = block_request((struct gh_blk *)d, b, n);
        if (!written) return virtio_broken(d);
        virtio_give(d, index, head, written);
        virtio_used(d, index);
    }
}

static void attach_block(const struct block_route *route, int fd, uint64_t sectors, bool writable)
{
    struct gh_blk *blk = route->disk;
    blk->route = route;
    blk->fd = fd;
    blk->config.sectors = sectors;
    // Allow the Linux 7.4 default request cap in one segment. A full chain still fits used.len.
    blk->config.size_max = 4 << 20;
    blk->config.seg_max = VQ_ENTRIES - 2;
    blk->writable = writable;
    blk->dev = (struct device){
        .type = VIRTIO_BLOCK, .queues = 1, .features = BLK_LIMITS | (writable ? BLK_FLUSH : BLK_RO),
        .bad_ring = bad_ring,
        .config = (const uint8_t *)&blk->config, .config_bytes = sizeof blk->config,
        .notify = block_notify, .interrupt = block_interrupt
    };
}

static int close_block(struct gh_blk *blk)
{
    int rc = 0;
    if (blk->writable && !sync_disk(blk)) rc = report("fsync disk", errno);
    if (close(blk->fd) && blk->writable) rc = report("close disk", errno);
    blk->dev = (struct device){0};
    blk->route = NULL;
    blk->fd = -1;
    blk->config.sectors = 0;
    blk->writable = false;
    return rc;
}

static struct gh_blk *find_block(const struct block_route *routes, uint64_t address)
{
    for (const struct block_route *r = routes; r->disk; ++r)
        if ((address - GUEST_VIRTIO) / 4096 == r->slot && r->disk->config.sectors)
            return r->disk;
    return NULL;
}

static int access_block(struct gh_blk *blk, struct Sm8750GunyahEvent *e)
{
    uint32_t at = e->address & 4095;
    if (e->width != 4 || (at & 3)) return 0;
    pthread_mutex_lock(&lock);
    if (e->event == kSm8750GunyahEventRead) {
        e->value = virtio_read(&blk->dev, at, 4);
    } else if (e->event == kSm8750GunyahEventWrite) {
        virtio_write(&blk->dev, at, (uint32_t)e->value);
        e->value = 0;
    } else failed = 1;
    pthread_mutex_unlock(&lock);
    return !failed;
}
