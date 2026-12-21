/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bounded raw-block receiver for the RAM installer over /dev/ttyGS0.
 *
 * Usage: blkstream <device> <partition_bytes> [heartbeat_path]
 *
 * Opens <device>, verifies its exact byte length matches <partition_bytes>,
 * prints "READY\n", then processes 24-byte little-endian frames on stdin:
 *   [0..3]   magic       = "PBLK"
 *   [4..7]   op          = 1 (WRITE), 2 (FILL_ZERO), 3 (FLUSH), 4 (DONE)
 *   [8..15]  start_block = 4096-byte block index
 *   [16..19] block_count = number of 4096-byte blocks
 *   [20..23] crc32       = IEEE 802.3 CRC-32 of WRITE payload (0 for other ops)
 *
 * WRITE payloads are CRC-verified in RAM before pwrite64 touches the device.
 * Any error prints "ERR <reason>\n" and exits non-zero without writing corrupt data.
 */

#ifdef BLKSTREAM_HOST_TEST
#define _POSIX_C_SOURCE 200809L
#endif

#include <stddef.h>
#include <stdint.h>

#ifdef BLKSTREAM_HOST_TEST
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#endif

static int64_t sys_read(int fd, void *buf, size_t n) {
    ssize_t r;
    do {
        r = read(fd, buf, n);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -errno : (int64_t)r;
}

static int64_t sys_write(int fd, const void *buf, size_t n) {
    ssize_t r;
    do {
        r = write(fd, buf, n);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -errno : (int64_t)r;
}

static int64_t sys_pwrite64(int fd, const void *buf, size_t n, uint64_t off) {
    ssize_t r;
    do {
        r = pwrite(fd, buf, n, (off_t)off);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -errno : (int64_t)r;
}

static int64_t sys_open_ro(const char *path) {
    int fd;
    do {
        fd = open(path, O_RDONLY);
    } while (fd < 0 && errno == EINTR);
    return fd < 0 ? -errno : fd;
}

static int64_t sys_open_rw(const char *path) {
    int fd;
    do {
        fd = open(path, O_RDWR);
    } while (fd < 0 && errno == EINTR);
    return fd < 0 ? -errno : fd;
}

static int64_t sys_open_trunc(const char *path) {
    int fd;
    do {
        fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    } while (fd < 0 && errno == EINTR);
    return fd < 0 ? -errno : fd;
}

static int64_t sys_close(int fd) {
    return close(fd) < 0 ? -errno : 0;
}

static int64_t sys_fsync(int fd) {
    int r;
    do {
        r = fsync(fd);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -errno : 0;
}

static int64_t sys_dev_size(int fd, uint64_t *out) {
#ifdef BLKGETSIZE64
    if (ioctl(fd, BLKGETSIZE64, out) == 0) {
        return 0;
    }
    if (errno != ENOTTY && errno != EINVAL) {
        return -errno;
    }
#endif
    struct stat st;
    if (fstat(fd, &st) < 0) {
        return -errno;
    }
    if (st.st_size < 0) {
        return -EINVAL;
    }
    *out = (uint64_t)st.st_size;
    return 0;
}

static int64_t sys_flush_buf(int fd) {
#ifdef BLKFLSBUF
    if (ioctl(fd, BLKFLSBUF, 0) == 0) {
        return 0;
    }
    if (errno == ENOTTY || errno == EINVAL) {
        return 0;
    }
    return -errno;
#else
    (void)fd;
    return 0;
#endif
}

static int64_t sys_monotonic_sec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (int64_t)ts.tv_sec;
    }
    return 0;
}

#else /* Freestanding Linux aarch64 */

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_TRUNC 01000
#define EINTR 4
#define CLOCK_MONOTONIC 1
#define BLKGETSIZE64 0x80081272UL
#define BLKFLSBUF 0x00001261UL

#define SYS_ioctl 29
#define SYS_openat 56
#define SYS_close 57
#define SYS_read 63
#define SYS_write 64
#define SYS_pwrite64 68
#define SYS_fsync 82
#define SYS_exit_group 94
#define SYS_clock_gettime 113

struct k_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

static inline int64_t sc4(int64_t num, int64_t a0, int64_t a1, int64_t a2, int64_t a3) {
    register int64_t x0 __asm__("x0") = a0;
    register int64_t x1 __asm__("x1") = a1;
    register int64_t x2 __asm__("x2") = a2;
    register int64_t x3 __asm__("x3") = a3;
    register int64_t x8 __asm__("x8") = num;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x8)
                     : "memory", "cc");
    return x0;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    while (n--) {
        *p++ = (unsigned char)c;
    }
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) {
        *d++ = *s++;
    }
    return dst;
}

static int64_t sys_read(int fd, void *buf, size_t n) {
    int64_t r;
    do {
        r = sc4(SYS_read, fd, (int64_t)(uintptr_t)buf, (int64_t)n, 0);
    } while (r == -EINTR);
    return r;
}

static int64_t sys_write(int fd, const void *buf, size_t n) {
    int64_t r;
    do {
        r = sc4(SYS_write, fd, (int64_t)(uintptr_t)buf, (int64_t)n, 0);
    } while (r == -EINTR);
    return r;
}

static int64_t sys_pwrite64(int fd, const void *buf, size_t n, uint64_t off) {
    int64_t r;
    do {
        r = sc4(SYS_pwrite64, fd, (int64_t)(uintptr_t)buf, (int64_t)n, (int64_t)off);
    } while (r == -EINTR);
    return r;
}

static int64_t sys_open_ro(const char *path) {
    int64_t r;
    do {
        r = sc4(SYS_openat, AT_FDCWD, (int64_t)(uintptr_t)path, O_RDONLY, 0);
    } while (r == -EINTR);
    return r;
}

static int64_t sys_open_rw(const char *path) {
    int64_t r;
    do {
        r = sc4(SYS_openat, AT_FDCWD, (int64_t)(uintptr_t)path, O_RDWR, 0);
    } while (r == -EINTR);
    return r;
}

static int64_t sys_open_trunc(const char *path) {
    int64_t r;
    do {
        r = sc4(SYS_openat, AT_FDCWD, (int64_t)(uintptr_t)path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    } while (r == -EINTR);
    return r;
}

static int64_t sys_close(int fd) {
    return sc4(SYS_close, fd, 0, 0, 0);
}

static int64_t sys_fsync(int fd) {
    int64_t r;
    do {
        r = sc4(SYS_fsync, fd, 0, 0, 0);
    } while (r == -EINTR);
    return r;
}

static int64_t sys_dev_size(int fd, uint64_t *out) {
    return sc4(SYS_ioctl, fd, (int64_t)BLKGETSIZE64, (int64_t)(uintptr_t)out, 0);
}

static int64_t sys_flush_buf(int fd) {
    return sc4(SYS_ioctl, fd, (int64_t)BLKFLSBUF, 0, 0);
}

static int64_t sys_monotonic_sec(void) {
    struct k_timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    if (sc4(SYS_clock_gettime, CLOCK_MONOTONIC, (int64_t)(uintptr_t)&ts, 0, 0) == 0) {
        return ts.tv_sec;
    }
    return 0;
}

#endif /* BLKSTREAM_HOST_TEST */

#define BLK_SIZE 4096U
#define MAX_WRITE_BLOCKS 1024U
#define ZERO_BUF_BLOCKS 256U
#define HEARTBEAT_INTERVAL_SEC 5

#define OP_WRITE 1U
#define OP_FILL_ZERO 2U
#define OP_FLUSH 3U
#define OP_DONE 4U

static uint8_t g_buf[MAX_WRITE_BLOCKS * BLK_SIZE];
static uint8_t g_zero[ZERO_BUF_BLOCKS * BLK_SIZE];
static uint32_t g_crc_table[256];

static void crc32_init(void) {
    for (uint32_t i = 0; i < 256U; ++i) {
        uint32_t c = i;
        for (int b = 0; b < 8; ++b) {
            c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
        }
        g_crc_table[i] = c;
    }
}

static uint32_t crc32_calc(const uint8_t *buf, size_t len) {
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        c = g_crc_table[(c ^ buf[i]) & 0xFFU] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFU;
}

static uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t load_le64(const uint8_t *p) {
    return (uint64_t)load_le32(p) | ((uint64_t)load_le32(p + 4) << 32);
}

static int write_all(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    while (n > 0) {
        int64_t r = sys_write(fd, p, n);
        if (r <= 0) {
            return -1;
        }
        p += (size_t)r;
        n -= (size_t)r;
    }
    return 0;
}

static int pwrite_all(int fd, const void *buf, size_t n, uint64_t off) {
    const uint8_t *p = (const uint8_t *)buf;
    while (n > 0) {
        int64_t r = sys_pwrite64(fd, p, n, off);
        if (r <= 0) {
            return -1;
        }
        p += (size_t)r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return 0;
}

static int read_exact(int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        int64_t r = sys_read(fd, p + got, n - got);
        if (r < 0) {
            return -1;
        }
        if (r == 0) {
            return got == 0 ? 0 : -1;
        }
        got += (size_t)r;
    }
    return 1;
}

static void reply(const char *msg) {
    size_t len = 0;
    while (msg[len] != '\0') {
        ++len;
    }
    (void)write_all(1, msg, len);
}

static int parse_u64(const char *s, uint64_t *out) {
    if (s == NULL || s[0] == '\0') {
        return -1;
    }
    uint64_t val = 0;
    for (size_t i = 0; s[i] != '\0'; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }
        uint64_t d = (uint64_t)(s[i] - '0');
        if (val > (UINT64_MAX - d) / 10U) {
            return -1;
        }
        val = val * 10U + d;
    }
    *out = val;
    return 0;
}

static size_t format_u64(uint64_t v, char *out) {
    char tmp[24];
    size_t n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    } while (v != 0);
    for (size_t i = 0; i < n; ++i) {
        out[i] = tmp[n - 1U - i];
    }
    return n;
}

static void refresh_heartbeat(const char *path, int64_t *last_mono, int force) {
    if (path == NULL || path[0] == '\0') {
        return;
    }
    int64_t now = sys_monotonic_sec();
    if (!force && now - *last_mono < HEARTBEAT_INTERVAL_SEC) {
        return;
    }
    *last_mono = now;

    char line[32];
    size_t len = 0;
    int64_t ufd = sys_open_ro("/proc/uptime");
    if (ufd >= 0) {
        char raw[64];
        int64_t r = sys_read((int)ufd, raw, sizeof(raw));
        (void)sys_close((int)ufd);
        if (r > 0) {
            size_t i = 0;
            while (i < (size_t)r && raw[i] >= '0' && raw[i] <= '9' && len < sizeof(line) - 2U) {
                line[len++] = raw[i++];
            }
        }
    }
    if (len == 0) {
        len = format_u64(now < 0 ? 0U : (uint64_t)now, line);
    }
    line[len++] = '\n';

    int64_t hfd = sys_open_trunc(path);
    if (hfd >= 0) {
        (void)write_all((int)hfd, line, len);
        (void)sys_close((int)hfd);
    }
}

int blkstream_main(int argc, char **argv) {
    if (argc != 3 && argc != 4) {
        reply("ERR args\n");
        return 1;
    }
    const char *device = argv[1];
    uint64_t part_bytes = 0;
    if (parse_u64(argv[2], &part_bytes) != 0 || part_bytes == 0 ||
        (part_bytes % BLK_SIZE) != 0 || part_bytes > (uint64_t)INT64_MAX) {
        reply("ERR size\n");
        return 1;
    }
    const char *heartbeat = (argc == 4) ? argv[3] : "/run/installer-active";
    uint64_t total_blocks = part_bytes / BLK_SIZE;

    int64_t fd64 = sys_open_rw(device);
    if (fd64 < 0) {
        reply("ERR open\n");
        return 1;
    }
    int fd = (int)fd64;

    uint64_t dev_bytes = 0;
    if (sys_dev_size(fd, &dev_bytes) != 0 || dev_bytes != part_bytes) {
        (void)sys_close(fd);
        reply("ERR devsize\n");
        return 1;
    }

    crc32_init();
    int64_t last_hb = 0;
    refresh_heartbeat(heartbeat, &last_hb, 1);
    reply("READY\n");

    for (;;) {
        uint8_t hdr[24];
        int rr = read_exact(0, hdr, sizeof(hdr));
        if (rr <= 0) {
            (void)sys_close(fd);
            reply("ERR eof\n");
            return 1;
        }
        if (hdr[0] != 'P' || hdr[1] != 'B' || hdr[2] != 'L' || hdr[3] != 'K') {
            (void)sys_close(fd);
            reply("ERR magic\n");
            return 1;
        }
        uint32_t op = load_le32(hdr + 4);
        uint64_t start_block = load_le64(hdr + 8);
        uint32_t block_count = load_le32(hdr + 16);
        uint32_t expected_crc = load_le32(hdr + 20);

        if (op == OP_WRITE) {
            if (block_count == 0 || block_count > MAX_WRITE_BLOCKS ||
                start_block > total_blocks || (uint64_t)block_count > total_blocks - start_block) {
                (void)sys_close(fd);
                reply("ERR range\n");
                return 1;
            }
            size_t bytes = (size_t)block_count * BLK_SIZE;
            if (read_exact(0, g_buf, bytes) != 1) {
                (void)sys_close(fd);
                reply("ERR read\n");
                return 1;
            }
            if (crc32_calc(g_buf, bytes) != expected_crc) {
                (void)sys_close(fd);
                reply("ERR crc\n");
                return 1;
            }
            if (pwrite_all(fd, g_buf, bytes, start_block * BLK_SIZE) != 0) {
                (void)sys_close(fd);
                reply("ERR write\n");
                return 1;
            }
            refresh_heartbeat(heartbeat, &last_hb, 0);
            reply("OK\n");
        } else if (op == OP_FILL_ZERO) {
            if (expected_crc != 0 || block_count == 0 ||
                start_block > total_blocks || (uint64_t)block_count > total_blocks - start_block) {
                (void)sys_close(fd);
                reply("ERR range\n");
                return 1;
            }
            uint64_t cur = start_block;
            uint64_t rem = block_count;
            while (rem > 0) {
                uint64_t step = rem > ZERO_BUF_BLOCKS ? ZERO_BUF_BLOCKS : rem;
                if (pwrite_all(fd, g_zero, (size_t)step * BLK_SIZE, cur * BLK_SIZE) != 0) {
                    (void)sys_close(fd);
                    reply("ERR write\n");
                    return 1;
                }
                cur += step;
                rem -= step;
                refresh_heartbeat(heartbeat, &last_hb, 0);
            }
            reply("OK\n");
        } else if (op == OP_FLUSH) {
            if (start_block != 0 || block_count != 0 || expected_crc != 0) {
                (void)sys_close(fd);
                reply("ERR args\n");
                return 1;
            }
            if (sys_fsync(fd) != 0) {
                (void)sys_close(fd);
                reply("ERR fsync\n");
                return 1;
            }
            if (sys_flush_buf(fd) != 0) {
                (void)sys_close(fd);
                reply("ERR flush\n");
                return 1;
            }
            refresh_heartbeat(heartbeat, &last_hb, 0);
            reply("OK\n");
        } else if (op == OP_DONE) {
            if (start_block != 0 || block_count != 0 || expected_crc != 0) {
                (void)sys_close(fd);
                reply("ERR args\n");
                return 1;
            }
            if (sys_fsync(fd) != 0) {
                (void)sys_close(fd);
                reply("ERR fsync\n");
                return 1;
            }
            if (sys_flush_buf(fd) != 0) {
                (void)sys_close(fd);
                reply("ERR flush\n");
                return 1;
            }
            if (sys_close(fd) != 0) {
                reply("ERR close\n");
                return 1;
            }
            refresh_heartbeat(heartbeat, &last_hb, 1);
            reply("OK\n");
            return 0;
        } else {
            (void)sys_close(fd);
            reply("ERR op\n");
            return 1;
        }
    }
}

#ifdef BLKSTREAM_HOST_TEST
int main(int argc, char **argv) {
    return blkstream_main(argc, argv);
}
#else
__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "mov x2, sp\n"
        "ldr x0, [x2]\n"
        "add x1, x2, #8\n"
        "and sp, x2, #-16\n"
        "bl blkstream_main\n"
        "mov x8, #94\n"
        "svc #0\n"
    );
}
#endif
