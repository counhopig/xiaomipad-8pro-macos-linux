/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Touch front end of the on-tablet installer. The backend writes one JSON state per line on
 * stdin and reads one JSON action per line from stdout.
 *
 * Without --headless it draws on /dev/fb0 and reads touch from evdev. With --headless it renders
 * into memory and also takes test lines on stdin: {"tap":[x,y]}, {"press":[x,y]}, {"move":[x,y]}, {"release":1},
 * {"tap":"label"}, {"press":"label"},
 * {"wait":ms} and {"shot":"file.ppm"}; time then advances only through them. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "cJSON.h"
#include "ui.h"

#ifdef INSTALLER_UI_DEVICE
#include <linux/kd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <wchar.h>
#endif

#define SCREEN_W 3200
#define SCREEN_H 2136

static int headless;
static uint32_t fake_ms;
static lv_display_t *disp;
static uint8_t *shot_buf;
static lv_point_t ptr_pt;
static int ptr_down;

static uint32_t tick_ms(void)
{
    if (headless)
        return fake_ms;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

void ui_send(cJSON *msg)
{
    char *s = cJSON_PrintUnformatted(msg);
    if (s) {
        fputs(s, stdout);
        fputc('\n', stdout);
        fflush(stdout);
        free(s);
    }
    cJSON_Delete(msg);
}

static void advance(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        fake_ms += 10;
        lv_timer_handler();
    }
}

static void write_shot(const char *path)
{
    lv_refr_now(disp);
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "cannot write %s: %s\n", path, strerror(errno));
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    uint8_t *row = malloc(SCREEN_W * 3);
    for (int y = 0; y < SCREEN_H; y++) {
        const uint8_t *src = shot_buf + (size_t)y * SCREEN_W * 4;
        for (int x = 0; x < SCREEN_W; x++) {
            row[x * 3] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4];
        }
        if (fwrite(row, 1, SCREEN_W * 3, f) != SCREEN_W * 3) {
            perror("write screenshot");
            exit(1);
        }
    }
    free(row);
    if (fclose(f)) {
        perror("finish screenshot");
        exit(1);
    }
}

static int integer_in(const cJSON *v, int limit)
{
    return cJSON_IsNumber(v) && v->valuedouble == v->valueint && v->valueint >= 0 && v->valueint < limit;
}

static int coordinates(const cJSON *v)
{
    if (!cJSON_IsArray(v) || cJSON_GetArraySize(v) != 2)
        return 0;
    const cJSON *x = cJSON_GetArrayItem(v, 0), *y = cJSON_GetArrayItem(v, 1);
    if (!integer_in(x, SCREEN_W) || !integer_in(y, SCREEN_H))
        return 0;
    ptr_pt = (lv_point_t){x->valueint, y->valueint};
    return 1;
}

static int test_line(cJSON *j)
{
    if (cJSON_GetObjectItemCaseSensitive(j, "screen"))
        return 0;
    if (cJSON_GetArraySize(j) != 1)
        return 1;
    cJSON *v;
    if ((v = cJSON_GetObjectItem(j, "mouse"))) {
        if (integer_in(v, 2))
            ui_mouse = v->valueint ? lv_indev_get_next(NULL) : NULL;
    } else if ((v = cJSON_GetObjectItem(j, "key"))) {
        if (integer_in(v, 3))
            ui_key(v->valueint - 1);
        advance(100);
    } else if ((v = cJSON_GetObjectItem(j, "fallback"))) {
        if (integer_in(v, 2))
            ui_fallback(v->valueint);
        advance(100);
    } else if ((v = cJSON_GetObjectItem(j, "touch"))) {
        if (!integer_in(v, 2))
            return 1;
        ptr_down = 0;
        ui_touch(v->valueint);
        advance(100);
    } else if ((v = cJSON_GetObjectItem(j, "press")) || (v = cJSON_GetObjectItem(j, "tap"))) {
        if (cJSON_IsString(v)) {
            if (!ui_locate(v->valuestring, &ptr_pt)) {
                fprintf(stderr, "no label \"%s\"\n", v->valuestring);
                exit(3);
            }
        } else if (!coordinates(v)) {
            return 1;
        }
        ptr_down = 1;
        advance(100);
        if (cJSON_GetObjectItem(j, "tap")) {
            ptr_down = 0;
            advance(100);
        }
    } else if ((v = cJSON_GetObjectItem(j, "move"))) {
        if (!coordinates(v))
            return 1;
        advance(100);
    } else if ((v = cJSON_GetObjectItem(j, "release"))) {
        if (!integer_in(v, 2) || v->valueint != 1)
            return 1;
        ptr_down = 0;
        advance(100);
    } else if ((v = cJSON_GetObjectItem(j, "wait"))) {
        if (integer_in(v, 60001))
            advance((uint32_t)v->valueint);
    } else if ((v = cJSON_GetObjectItem(j, "shot"))) {
        if (cJSON_IsString(v) && *v->valuestring)
            write_shot(v->valuestring);
    } else {
        return 0;
    }
    return 1;
}

static void handle_line(char *line)
{
    cJSON *j = cJSON_ParseWithOpts(line, NULL, true);
    if (!j || !cJSON_IsObject(j)) {
        fprintf(stderr, "invalid state\n");
        cJSON_Delete(j);
        return;
    }
    if (headless && test_line(j)) {
        cJSON_Delete(j);
        return;
    }
    ui_show(j); /* takes ownership */
}

static void headless_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    lv_display_flush_ready(d);
}

static void headless_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = ptr_pt;
    /* The THP daemon and the test protocol use logical landscape points.
     * LVGL 9.6 indev_pointer_proc expects physical framebuffer points and
     * applies lv_display_rotate_point before hit testing. */
    if (lv_display_get_rotation(disp) == LV_DISPLAY_ROTATION_90)
        data->point = (lv_point_t){ptr_pt.y, SCREEN_W - 1 - ptr_pt.x};
    data->state = ptr_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

#ifdef INSTALLER_UI_DEVICE
#include <linux/fb.h>
#include <sys/stat.h>

static int touch_fd = -1;
static lv_indev_t *pointer;
#define BIT_SET(a, n) ((a)[(n) / 8] & (1u << ((n) % 8)))

/* Accept only the RAM processor. A cover and a stylus both have absolute axes.
 * Keep the checked descriptor open so removing/replacing an event node cannot
 * give a different device the held confirmation. */
static int direct_panel(int fd)
{
    struct input_id id;
    char name[96] = {0};
    uint8_t prop[INPUT_PROP_MAX / 8 + 1] = {0}, keys[KEY_MAX / 8 + 1] = {0};
    uint8_t axes[ABS_MAX / 8 + 1] = {0};
    struct input_absinfo x, y;
    return ioctl(fd, EVIOCGID, &id) == 0 && id.bustype == BUS_VIRTUAL &&
           id.vendor == 0x2717 && id.product == 0x3653 &&
           ioctl(fd, EVIOCGNAME(sizeof name - 1), name) > 0 && !strcmp(name, "Installer THP fingers") &&
           ioctl(fd, EVIOCGPROP(sizeof prop), prop) > 0 && BIT_SET(prop, INPUT_PROP_DIRECT) &&
           !BIT_SET(prop, INPUT_PROP_POINTER) &&
           ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) > 0 && BIT_SET(keys, BTN_TOUCH) &&
           !BIT_SET(keys, BTN_TOOL_PEN) && !BIT_SET(keys, KEY_A) &&
           ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes) > 0 && BIT_SET(axes, ABS_MT_POSITION_X) &&
           BIT_SET(axes, ABS_MT_POSITION_Y) && BIT_SET(axes, ABS_MT_TRACKING_ID) &&
           ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &x) == 0 && x.minimum == 0 && x.maximum == SCREEN_W - 1 &&
           ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &y) == 0 && y.minimum == 0 && y.maximum == SCREEN_H - 1;
}

static void touch_scan(lv_timer_t *timer)
{
    (void)timer;
    for (int i = 0; touch_fd < 0 && i < 64; i++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0)
            continue;
        uint8_t keys[KEY_MAX / 8 + 1] = {0};
        if (!direct_panel(fd) || ioctl(fd, EVIOCGKEY(sizeof keys), keys) < 0 || BIT_SET(keys, BTN_TOUCH)) {
            close(fd);
            continue;
        }
        touch_fd = fd;
        ui_touch(1);
    }
}

/* THP emits a single, validated contact in native landscape coordinates.
 * Keep the previous coordinates until SYN_REPORT. */
static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    static lv_point_t pending;
    static int down;
    struct input_event e;
    while (touch_fd >= 0) {
        ssize_t n = read(touch_fd, &e, sizeof e);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno == EAGAIN)
            break;
        if (n != sizeof e || (e.type == EV_SYN && e.code == SYN_DROPPED)) {
            close(touch_fd);
            touch_fd = -1;
            down = ptr_down = 0;
            lv_indev_reset(indev, NULL);
            ui_touch(0);
            break;
        }
        if (e.type == EV_ABS && e.code == ABS_MT_POSITION_X)
            pending.x = e.value;
        if (e.type == EV_ABS && e.code == ABS_MT_POSITION_Y)
            pending.y = e.value;
        if (e.type == EV_KEY && e.code == BTN_TOUCH)
            down = e.value == 1;
        if (e.type == EV_SYN && e.code == SYN_REPORT) {
            ptr_pt = pending;
            ptr_down = down;
            data->continue_reading = true;
            break;
        }
    }
    headless_read(indev, data);
}

/* Use the same event-node range and hotplug cadence as touch_scan. */
enum { NAVIGATE = 1, ACTIVATE = 2 };
static unsigned capabilities[64];
static int inputs[64], mouse = -1, down;
static lv_point_t position = {SCREEN_W / 2, SCREEN_H / 2};
static lv_obj_t *cursor;

static void scan_inputs(lv_timer_t *timer)
{
    (void)timer;
    for (int i = 0; i < 64; i++) {
        if (inputs[i])
            continue;
        char path[32];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0)
            continue;
        uint8_t keys[KEY_MAX / 8 + 1] = {0}, rel[REL_MAX / 8 + 1] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) > 0 && !BIT_SET(keys, BTN_TOUCH)) {
            if (mouse < 0 && BIT_SET(keys, BTN_LEFT) && ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel) > 0 &&
                BIT_SET(rel, REL_X) && BIT_SET(rel, REL_Y)) {
                mouse = fd;
                lv_obj_set_hidden(cursor, false);
            }
            if (BIT_SET(keys, KEY_VOLUMEUP) || BIT_SET(keys, KEY_VOLUMEDOWN))
                capabilities[i] |= NAVIGATE;
            if (BIT_SET(keys, KEY_POWER) || BIT_SET(keys, KEY_ENTER))
                capabilities[i] |= ACTIVATE;
            if (fd == mouse || capabilities[i]) {
                inputs[i] = fd + 1;
                continue;
            }
        }
        close(fd);
    }
}

static void read_inputs(lv_indev_t *device, lv_indev_data_t *data)
{
    for (int i = 0; i < 64; i++) {
        int fd = inputs[i] - 1;
        struct input_event e;
        /* Bound each node to 16 reads per tick, leaving time for peers and rendering. */
        for (int nread = 0; fd >= 0 && nread < 16; nread++) {
            ssize_t n = read(fd, &e, sizeof e);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && errno == EAGAIN)
                break;
            if (n != sizeof e || (e.type == EV_SYN && e.code == SYN_DROPPED)) {
                if (fd == mouse) {
                    lv_indev_reset(device, NULL);
                    lv_obj_set_hidden(cursor, true);
                    mouse = -1;
                    down = 0;
                }
                inputs[i] = capabilities[i] = 0;
                close(fd);
                break;
            }
            if (e.type == EV_KEY && e.value == 1) {
                if (e.code == KEY_VOLUMEUP || e.code == KEY_VOLUMEDOWN)
                    ui_key(e.code == KEY_VOLUMEUP ? -1 : 1);
                if (e.code == KEY_POWER || e.code == KEY_ENTER)
                    ui_key(0);
            }
            if (fd != mouse)
                continue;
            if (e.type == EV_REL && e.code == REL_X)
                position.x = LV_CLAMP(0, (int64_t)position.x + e.value, SCREEN_W - 1);
            if (e.type == EV_REL && e.code == REL_Y)
                position.y = LV_CLAMP(0, (int64_t)position.y + e.value, SCREEN_H - 1);
            if (e.type == EV_KEY && e.code == BTN_LEFT)
                down = e.value == 1;
            if (e.type == EV_SYN && e.code == SYN_REPORT)
                break;
        }
    }
    unsigned available = 0;
    for (int i = 0; i < 64; i++)
        available |= capabilities[i];
    ui_fallback(mouse >= 0 || available == (NAVIGATE | ACTIVATE));
    data->point = position;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static int framebuffer_init(const char *path)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return errno;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f)) {
        int error = errno;
        close(fd);
        return error;
    }
    close(fd);
    int valid = ((v.xres == SCREEN_W && v.yres == SCREEN_H) ||
                 (v.xres == SCREEN_H && v.yres == SCREEN_W)) && !v.xoffset && !v.yoffset &&
                v.bits_per_pixel == 32 && v.green.offset == 8 &&
                ((v.blue.offset == 0 && v.red.offset == 16) || (v.red.offset == 0 && v.blue.offset == 16)) &&
                f.line_length >= v.xres * 4 && (uint64_t)f.line_length * v.yres <= f.smem_len;
    if (!valid)
        return EINVAL;

    /* LVGL reopens the path and owns that fd and mapping, even on a partial failure. */
    disp = lv_linux_fbdev_create();
    if (!disp)
        return ENOMEM;
    errno = 0;
    if (lv_linux_fbdev_set_file(disp, path) != LV_RESULT_OK) {
        int error = errno;
        lv_display_delete(disp);
        disp = NULL;
        return error ? error : EINVAL;
    }
    if (lv_display_get_horizontal_resolution(disp) == SCREEN_H)
        lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_90);
    return 0;
}

static void device_init(void)
{
    int tty = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (tty >= 0) {
        ioctl(tty, KDSETMODE, KD_GRAPHICS);
        close(tty);
    }
    /* LVGL reports syscall errors with perror. On an unoriented write-only log,
     * glibc's first perror can replace the device errno with EINVAL. */
    fwide(stderr, -1);
    for (int i = 0; i < 8; ++i) {
        char path[32];
        snprintf(path, sizeof path, "/dev/fb%d", i);
        int error = framebuffer_init(path);
        /* msm_kms.c removes simpledrm before drm_client_setup. If init's last
         * poll lands in the gap, give fb0 the same 50 x 100 ms here. */
        for (int n = 0; i == 0 && n < 50 && (error == ENOENT || error == ENODEV || error == ENXIO); n++) {
            usleep(100000);
            error = framebuffer_init(path);
        }
        if (error)
            continue;
        pointer = lv_indev_create();
        lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(pointer, touch_read);
        lv_indev_set_display(pointer, disp);
        lv_indev_t *aux = lv_indev_create();
        lv_indev_set_type(aux, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(aux, read_inputs);
        lv_indev_set_display(aux, disp);
        cursor = lv_obj_create(lv_layer_top());
        lv_obj_set_size(cursor, 32, 32);
        lv_obj_set_style_bg_color(cursor, lv_color_hex(0xffbe42), 0);
        lv_obj_set_hidden(cursor, true);
        lv_indev_set_cursor(aux, cursor);
        ui_mouse = aux;
        lv_timer_ready(lv_timer_create(scan_inputs, 1000, NULL));
        lv_timer_ready(lv_timer_create(touch_scan, 1000, NULL));
        return;
    }
    fprintf(stderr, "no compatible framebuffer, use USB recovery\n");
    exit(1);
}
#endif

static void headless_init(void)
{
    if (headless == 2) {
        disp = lv_display_create(SCREEN_H, SCREEN_W);
        lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_90);
    } else {
        disp = lv_display_create(SCREEN_W, SCREEN_H);
    }
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    size_t size = (size_t)SCREEN_W * SCREEN_H * 4;
    shot_buf = malloc(size);
    lv_display_set_buffers(disp, shot_buf, NULL, size, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, headless_flush);
    lv_indev_t *p = lv_indev_create();
    lv_indev_set_type(p, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(p, headless_read);
    lv_indev_set_display(p, disp);
}

static void usage(void)
{
    fprintf(stderr, "usage: installer-ui [--headless|--headless-portrait] [--lang zh|en] [--font FILE]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *lang = "zh", *font = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--headless"))
            headless = 1;
        else if (!strcmp(argv[i], "--headless-portrait"))
            headless = 2;
        else if (!strcmp(argv[i], "--lang") && i + 1 < argc)
            lang = argv[++i];
        else if (!strcmp(argv[i], "--font") && i + 1 < argc)
            font = argv[++i];
        else
            usage();
    }
    lv_init();
    lv_tick_set_cb(tick_ms);
    if (headless)
        headless_init();
    else {
#ifdef INSTALLER_UI_DEVICE
        device_init();
#else
        fprintf(stderr, "this build only runs --headless\n");
        return 2;
#endif
    }
    if (ui_init(disp, font, !strcmp(lang, "en")) != 0)
        return 1;

    /* Device input stays unavailable until evdev opens. Headless has a virtual pointer. */
    if (headless)
        ui_touch(1);
    fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    static char buf[1 << 16];
    size_t len = 0;
    int discarding = 0;
    for (;;) {
        uint32_t wait = headless ? 0 : lv_timer_handler();
        struct pollfd pfd = { .fd = 0, .events = POLLIN };
        int timeout = headless ? -1 : (int)(wait > 50 ? 50 : wait);
        if (poll(&pfd, 1, timeout) <= 0)
            continue;
        ssize_t n = read(0, buf + len, sizeof(buf) - 1 - len);
        if (n == 0)
            return 0;
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR)
                continue;
            return 1;
        }
        len += (size_t)n;
        char *start = buf, *nl;
        while ((nl = memchr(start, '\n', len - (size_t)(start - buf)))) {
            *nl = 0;
            if (!discarding && !memchr(start, 0, (size_t)(nl - start)))
                handle_line(start);
            discarding = 0;
            start = nl + 1;
        }
        len -= (size_t)(start - buf);
        memmove(buf, start, len);
        if (discarding || len == sizeof(buf) - 1) {
            discarding = 1;
            len = 0;
        }
        if (headless)
            advance(20);
    }
}
