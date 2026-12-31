// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef GUNYAH_P9_DEV_H
#define GUNYAH_P9_DEV_H

#include "../Virtio.h"
#include "p9_ops.h"
#include "diagnostic.h"
#include <stdio.h>

// Linux virtio_ids.h and virtio_9p.h (VIRTIO_9P_F_MOUNT_TAG is bit 0).
enum { P9_DEVICE_ID = 9, P9_MOUNT_TAG = 1 << 0, P9_TAG_BYTES = 32 };

// Keep off stack at a stable address. Serialize MMIO, dispatch and teardown.
// The caller keeps shared RAM mapped and supplies a non-reentrant interrupt.
struct p9_dev {
    struct device dev;
    struct p9_session session;
    uint8_t config[2 + P9_TAG_BYTES];
    uint8_t request[P9_MAX_FRAME], reply[P9_MAX_FRAME];
};

static inline void p9_dev_reset(struct device *d)
{
    struct p9_dev *p = (struct p9_dev *)d;
    p9_fids_reset(&p->session.fids);
    p->session.msize = 0;
}

static inline void p9_bad_ring(const char *reason, unsigned count, unsigned flags)
{
    char line[192];
    int len = snprintf(line, sizeof line, "virtio-9p: %s desc=%u flags=%#x\n", reason, count, flags);
    if (len > 0 && (size_t)len < sizeof line) diagnostic(line, (size_t)len);
}

// virtio_take has snapshotted the descriptors and checked every RAM span.
// Require nonempty OUT then IN runs, each bounded by one 9P frame.
static inline uint32_t p9_chain(struct p9_dev *p, const struct buffer *b, unsigned n)
{
    unsigned split = 0;
    size_t len = 0, cap = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (!b[i].bytes) return 0;
        if (b[i].write) {
            if (b[i].bytes > sizeof p->reply - cap) return 0;
            cap += b[i].bytes;
        } else {
            if (cap || b[i].bytes > sizeof p->request - len) return 0;
            len += b[i].bytes;
            ++split;
        }
    }
    if (!len || !cap) return 0;
    size_t pos = 0;
    for (unsigned i = 0; i < split; ++i) {
        memcpy(p->request + pos, b[i].at, b[i].bytes);
        pos += b[i].bytes;
    }
    size_t bytes = p9_dispatch(&p->session, p->request, len, p->reply, cap);
    return virtio_fill(b + split, n - split, p->reply, (uint32_t)bytes);
}

static inline void p9_notify(struct device *d, unsigned index)
{
    if (!(d->status & VIRTIO_FEATURES_OK)) return;
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    unsigned n;
    while ((n = virtio_take(d, index, b, &head))) {
        uint32_t written = p9_chain((struct p9_dev *)d, b, n);
        if (!written) {
            char line[96];
            int len = snprintf(line, sizeof line, "virtio-9p: invalid chain or frame desc=%u\n", n);
            if (len > 0 && (size_t)len < sizeof line) diagnostic(line, (size_t)len);
            virtio_broken(d);
            return;
        }
        virtio_give(d, index, head, written);
        virtio_used(d, index);
    }
}

// Transfer the pinned root on success only. Use fresh or closed storage.
static inline int p9_dev_init(struct p9_dev *p, struct gh_fs_root root, const char *tag,
                              const struct region *shared, void (*interrupt)(struct device *))
{
    if (root.fd < 0 || !tag || !*tag || !shared || !shared->at || !interrupt)
        return gh_fs_fail(EINVAL);
    unsigned len = 0;
    while (tag[len]) {
        if (len == P9_TAG_BYTES || tag[len] < ' ' || tag[len] > '~')
            return gh_fs_fail(EINVAL);
        ++len;
    }
    memset(p, 0, sizeof *p);
    p->session.fids.root = root;
    p->config[0] = (uint8_t)len; // little-endian u16, high byte zero
    memcpy(p->config + 2, tag, len);
    p->dev = (struct device){
        .type = P9_DEVICE_ID, .queues = 1, .features = P9_MOUNT_TAG,
        .config = p->config, .config_bytes = 2 + len, .shared = shared,
        .notify = p9_notify, .interrupt = interrupt, .reset = p9_dev_reset,
        .bad_ring = p9_bad_ring
    };
    return 0;
}

static inline int p9_dev_close(struct p9_dev *p)
{
    virtio_write(&p->dev, 0x70, 0);
    int fd = p->session.fids.root.fd;
    p->session.fids.root.fd = -1;
    p->dev = (struct device){0};
    return close(fd);
}
#endif
