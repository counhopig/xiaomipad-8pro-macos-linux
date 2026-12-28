/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Link the device UI and LVGL against a file-backed fb0 and a deterministic
 * clock. No open or ioctl may reach the host's console or input devices. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int tick, fb = -1;

int __real_open(const char *, int, ...);
void *__real_mmap(void *, size_t, int, int, int, off_t);

static int fault(const char *stage)
{
    return tick == 3 && !strcmp(getenv("fault"), stage);
}

static void check_closed(void)
{
    assert(fb < 0 || (fcntl(fb, F_GETFD) < 0 && errno == EBADF));
}

int __wrap_open(const char *path, int flags, ...)
{
    if (strcmp(path, "/dev/fb0")) {
        errno = ENOENT;
        return -1;
    }
    check_closed();
    dprintf(2, "fb0 open %d\n", tick);
    if (fault("denied") || (fb >= 0 && fault("reopen"))) {
        errno = fault("denied") ? EACCES : ENOENT;
        return -1;
    }
    return fb = __real_open("fb0", flags);
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    assert(fd == fb);
    if (request == FBIOBLANK)
        return 0;
    va_list args;
    va_start(args, request);
    if (request == FBIOGET_VSCREENINFO) {
        struct fb_var_screeninfo *v = va_arg(args, struct fb_var_screeninfo *);
        *v = (struct fb_var_screeninfo){.xres = 3200, .yres = 2136, .bits_per_pixel = 32,
                                        .green.offset = 8, .red.offset = 16};
    } else {
        assert(request == FBIOGET_FSCREENINFO);
        struct fb_fix_screeninfo *f = va_arg(args, struct fb_fix_screeninfo *);
        *f = (struct fb_fix_screeninfo){.line_length = 3200 * 4, .smem_len = 3200 * 2136 * 4};
    }
    va_end(args);
    if (fault("ioctl")) {
        errno = ENODEV;
        return -1;
    }
    return 0;
}

void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
    if (fd == fb && fd >= 0) {
        if (fault("mmap")) {
            errno = ENXIO;
            return MAP_FAILED;
        }
        if (ftruncate(fd, len))
            return MAP_FAILED;
        dprintf(2, "fb0 mapped %d\n", tick);
    }
    return __real_mmap(addr, len, prot, flags, fd, offset);
}

int __wrap_usleep(useconds_t us)
{
    tick++;
    assert(us == 100000 && tick <= 50);
    check_closed();
    fb = -1;
    if (tick == 3 && !fault("missing")) {
        int fd = __real_open("fb0", O_CREAT | O_EXCL | O_RDWR, 0600);
        assert(fd >= 0);
        close(fd);
        FILE *name = fopen("name", "w");
        assert(name);
        fputs("msmdrmfb\n", name);
        fclose(name);
    }
    return 0;
}
