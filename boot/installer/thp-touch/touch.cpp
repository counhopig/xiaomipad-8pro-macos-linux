// SPDX-License-Identifier: Apache-2.0
// Single direct contact for the installer. Frame processing is pinned in installer.lock.toml.
#include "live_pipeline.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <linux/uinput.h>
#include <poll.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

using namespace nvt;

static void require(bool ok) {
    if (!ok) throw std::runtime_error("touch unavailable");
}

static Calibration calibration(std::istream &in, int panel) {
    Calibration c{};
    int vendor = 0;
    in >> vendor >> c.edge_base >> c.edge_size >> c.edge_gain;
    require((panel == 4 || panel == 26) && panel == vendor);
    c.column_maximum = 32000;
    c.row_maximum = 21360;
    for (int &n : c.row_map) in >> n;
    for (int &n : c.column_map) in >> n;
    require(!in.fail() && (in >> std::ws).eof() && c.edge_base <= 10000 && c.edge_gain <= 10000);
    c.validate();
    return c;
}

// Do not transfer a held control between fingers. A second contact cancels
// the gesture until every finger has lifted. Coordinates are tenths of a pixel.
class Pointer {
    int active = -1;
    bool blocked = false;
public:
    std::vector<input_event> report(std::span<const Slot> slots) {
        std::vector<input_event> events;
        auto emit = [&](unsigned short type, unsigned short code, int value) {
            events.push_back({{}, type, code, value});
        };
        if (slots.empty()) blocked = false;
        else if (slots.size() != 1 || (active >= 0 && active != slots.front().tracking_id))
            blocked = true;
        const bool down = !blocked && !slots.empty();
        if (!down && active < 0) return events;
        emit(EV_KEY, BTN_TOUCH, down);
        emit(EV_ABS, ABS_MT_SLOT, 0);
        if (!down || active < 0) {
            active = down ? slots.front().tracking_id : -1;
            emit(EV_ABS, ABS_MT_TRACKING_ID, down ? active & 65535 : -1);
        }
        if (down) {
            const auto &c = slots.front().contact;
            emit(EV_ABS, ABS_MT_POSITION_X, std::clamp(c.x / 10, 0, 3199));
            // CSOT mapping and the qualified BOE unit's piano-touch-flip=2.
            emit(EV_ABS, ABS_MT_POSITION_Y, 2135 - std::clamp(c.y / 10, 0, 2135));
        }
        emit(EV_SYN, SYN_REPORT, 0);
        return events;
    }
};

#ifndef HOST_TEST
static int create_input() {
    int fd = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
    require(fd >= 0);
    for (int ev : {EV_ABS, EV_KEY}) require(!ioctl(fd, UI_SET_EVBIT, ev));
    require(!ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT) && !ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH));
    auto axis = [&](unsigned short code, int maximum) {
        uinput_abs_setup info{};
        info.code = code;
        info.absinfo.maximum = maximum;
        require(!ioctl(fd, UI_SET_ABSBIT, code) && !ioctl(fd, UI_ABS_SETUP, &info));
    };
    axis(ABS_MT_SLOT, 1);
    axis(ABS_MT_TRACKING_ID, 65535);
    axis(ABS_MT_POSITION_X, 3199);
    axis(ABS_MT_POSITION_Y, 2135);
    uinput_setup setup{};
    setup.id = {BUS_VIRTUAL, 0x2717, 0x3653, 1};
    std::strcpy(setup.name, "Installer THP fingers");
    require(!ioctl(fd, UI_DEV_SETUP, &setup) && !ioctl(fd, UI_DEV_CREATE));
    return fd;
}

static uint64_t now() {
    timespec ts{};
    require(clock_gettime(CLOCK_BOOTTIME, &ts) == 0);
    return uint64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

int main(int argc, char **argv) try {
    if (argc != 2 || std::strncmp(argv[1], "/dev/nvt-thp-", 13) || std::strchr(argv[1] + 5, '/')) {
        std::fprintf(stderr, "usage: thp-touch /dev/nvt-thp-DEVICE\n");
        return 2;
    }
    std::ifstream sys(std::string("/sys/class/misc/") + (argv[1] + 5) + "/device/panel_vendor");
    std::string panel;
    std::getline(sys, panel);
    std::ifstream input("/run/owner/electrodes");
    Calibration c = calibration(input, panel == "boe" ? 26 : panel == "csot" ? 4 : -1);
    for (const char *which : {"boe", "csot"}) {
        auto path = std::string("/lib/firmware/novatek/piano/novatek_nt36532_piano_fw_") + which + ".bin";
        require(!access(path.c_str(), R_OK));
    }
    int fd = open(argv[1], O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    struct stat st{};
    require(fd >= 0 && !fstat(fd, &st) && S_ISCHR(st.st_mode));
    int output = -1;
    Pointer pointer;
    StreamReader reader;
    uint64_t last = now();
    LivePipeline pipeline(c, [&](auto slots) {
        last = now();
        if (output < 0) {
            if (!slots.empty()) return; // start only on a verified idle baseline
            output = create_input();
        }
        auto events = pointer.report(slots);
        if (!events.empty()) {
            auto bytes = ssize_t(events.size() * sizeof(input_event));
            require(write(output, events.data(), bytes) == bytes);
        }
    });
    std::array<uint8_t, 16384> buffer;
    for (;;) {
        pollfd p{fd, POLLIN, 0};
        int rc = poll(&p, 1, 25);
        if (rc < 0 && errno == EINTR) continue;
        require(rc >= 0 && !(p.revents & (POLLERR | POLLHUP | POLLNVAL)));
        if (p.revents & POLLIN) {
            ssize_t n = read(fd, buffer.data(), buffer.size());
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            require(n > 0);
            reader.feed(std::span(buffer.data(), n), [&](const auto &record) { pipeline.feed(record, now()); });
        }
        pipeline.expire(now());
        require(now() - last < 5000000000ULL);
    }
} catch (const std::exception &) {
    // Closing the uinput fd releases every contact. No raw frame or vendor data in logs.
    return 1;
}
#endif
