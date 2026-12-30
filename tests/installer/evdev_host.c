/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exercise the device callbacks with a memory display and nonblocking pipes. */
#include <assert.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int event_open(const char *, int);
static int event_ioctl(int, unsigned long, void *);
#define open event_open
#define ioctl(fd, request, arg) event_ioctl(fd, request, (void *)(arg))
#define main installer_main
#include "main.c"
#undef main
#undef ioctl

static int nodes[2][2];

static int event_open(const char *path, int flags)
{
    if (!strcmp(path, "/dev/input/event0"))
        return nodes[0][0];
    if (!strcmp(path, "/dev/input/event1"))
        return nodes[1][0];
    return -1;
}

static int event_ioctl(int fd, unsigned long request, void *bits)
{
    assert(request == EVIOCGBIT(EV_KEY, KEY_MAX / 8 + 1));
    int key = fd == nodes[0][0] ? KEY_POWER : KEY_VOLUMEDOWN;
    ((uint8_t *)bits)[key / 8] |= 1u << (key % 8);
    return KEY_MAX / 8 + 1;
}

int main(int argc, char **argv)
{
    headless = 1;
    lv_init();
    headless_init();
    assert(argc == 2 && ui_init(disp, argv[1], 0) == 0);
    ui_touch(0);
    lv_point_t point;
    lv_indev_data_t data = {0};
    nodes[1][0] = -1;
    for (int i = 0; i < 2; i++) {
        assert(pipe(nodes[i]) == 0);
        assert(fcntl(nodes[i][0], F_SETFL, O_NONBLOCK) == 0);
        scan_inputs(NULL);
        read_inputs(NULL, &data);
        ui_show(cJSON_Parse("{\"screen\":\"welcome\"}"));
        assert(ui_locate("触控不可用 · Touch unavailable", &point) == !i);
    }
    struct input_event burst[128] = {0};
    assert(write(nodes[1][1], burst, sizeof burst) == sizeof burst);
    read_inputs(NULL, &data);
    int left;
    assert(!data.continue_reading && !ioctl(nodes[1][0], FIONREAD, &left));
    assert(left > 0 && left < sizeof burst);
    close(nodes[1][1]);
    for (int i = 0; i < 129; i++)
        read_inputs(NULL, &data);
    ui_show(cJSON_Parse("{\"screen\":\"welcome\"}"));
    assert(ui_locate("触控不可用 · Touch unavailable", &point));
    return 0;
}
