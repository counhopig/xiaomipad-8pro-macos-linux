// SPDX-License-Identifier: BSD-2-Clause-Patent
// One named VM per process. Serialize both queues and reset with MMIO.
#include "../Virtio.h"

int gh_ring(uint32_t, uint32_t);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int kick[2];
static atomic_int failed;
static uint8_t input[4096];
static size_t pos, end;

static void interrupt(struct device *d)
{
    (void)d;
    if (check("Ring", gh_ring(client, GUEST_BELL))) failed = 1;
}

static void notify(struct device *d, unsigned index)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    unsigned n;
    if (!(d->status & VIRTIO_FEATURES_OK)) return;
    while (!failed && (index || pos < end) && (n = virtio_take(d, index, b, &head))) {
        uint64_t total = 0;
        for (unsigned i = 0; i < n; ++i) {
            if (b[i].write != (index == 0)) return virtio_broken(d);
            total += b[i].bytes;
        }
        if (!total || total > (1u << 20)) return virtio_broken(d);
        uint32_t written = 0;
        if (index) {
            for (unsigned i = 0; i < n; ++i)
                if (!transmit(b[i].at, b[i].bytes)) {
                    failed = 1;
                    return;
                }
        } else {
            written = virtio_fill(b, n, input + pos, (uint32_t)(end - pos));
            pos += written;
            // One outstanding chunk. Wake the reader only when fully consumed.
            if (pos == end && write(kick[1], "x", 1) != 1) failed = 1;
        }
        virtio_give(d, index, head, written);
        virtio_used(d, index);
    }
}

// All of Linux RAM is coherent and identity mapped. Keep VERSION_1 and
// ACCESS_PLATFORM (Linux DMA API), without a restricted bounce pool.
static struct device console = {
    .type = VIRTIO_CONSOLE, .queues = 2, .notify = notify, .interrupt = interrupt
};

static bool resized;

static void signal_size(void)
{
    const unsigned ready = VIRTIO_DRIVER_OK | VIRTIO_FEATURES_OK;
    if (resized && (console.accepted & 1) &&
        (console.status & (ready | VIRTIO_NEEDS_RESET)) == ready) {
        resized = false;
        virtio_raise(&console, VIRTIO_INT_CONFIG);
    }
}

// Virtio 1.2 section 5.3.4: little-endian columns then rows.
static void read_console_size(void)
{
    static uint16_t size[2];
    struct winsize ws;
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) || !ws.ws_col || !ws.ws_row) return;
    const uint16_t next[] = {ws.ws_col, ws.ws_row};
    if (memcmp(size, next, sizeof size)) {
        memcpy(size, next, sizeof size);
        console.features |= 1; // VIRTIO_CONSOLE_F_SIZE
        console.config = (const uint8_t *)size;
        console.config_bytes = sizeof size;
        ++console.generation;
        resized = true;
    }
}

// TX can hold lock until wait_stop hangs up wakeup. Keep that waiter
// independent of this thread, including while a resize is pending.
static void *watch_size(void *unused)
{
    (void)unused;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGWINCH);
    while (!finished) {
        int sig;
        if (check("sigwait WINCH", sigwait(&set, &sig))) {
            finish(0);
            break;
        }
        pthread_mutex_lock(&lock);
        if (!finished) {
            read_console_size();
            signal_size();
        }
        pthread_mutex_unlock(&lock);
        if (failed) finish(0);
    }
    return NULL;
}

static int access_console(struct Sm8750GunyahEvent *e)
{
    uint32_t at = (uint32_t)(e->address - GUEST_VIRTIO);
    bool dimension = raw_console && e->event == kSm8750GunyahEventRead &&
                     (at == 0x100 || at == 0x102) && e->width == 2;
    if (!dimension && (e->width != 4 || (at & 3))) return 0;
    pthread_mutex_lock(&lock);
    if (e->event == kSm8750GunyahEventRead) {
        e->value = virtio_read(&console, at, e->width);
    } else if (e->event == kSm8750GunyahEventWrite) {
        virtio_write(&console, at, (uint32_t)e->value);
        if (raw_console && at == 0x70) {
            if (!(uint32_t)e->value) {
                // Reset discards pending interrupts. Re-probe sees the current size.
                read_console_size();
                resized = false;
            } else signal_size();
        }
        e->value = 0;
        // RX descriptors may have been posted before DRIVER_OK.
        if (at == 0x70) notify(&console, 0);
    } else failed = 1;
    int ok = !failed;
    pthread_mutex_unlock(&lock);
    return ok;
}

static void *receive(void *unused)
{
    (void)unused;
    struct pollfd fds[] = {{STDIN_FILENO, POLLIN, 0}, {wakeup[0], POLLIN, 0}};
    for (;;) {
        if (poll(fds, 2, -1) < 0) break;
        if (fds[1].revents) return NULL;
        if (fds[0].fd == kick[0]) {
            char ack;
            if (read(kick[0], &ack, 1) != 1) break;
            fds[0].fd = STDIN_FILENO;
            continue;
        }
        uint8_t chunk[sizeof input];
        ssize_t n = read(STDIN_FILENO, chunk, sizeof chunk);
        if (!n) {
            if (raw_console) finish(0);
            return NULL;
        }
        if (n < 0) {
            if (errno == EAGAIN) continue;
            break;
        }
        pthread_mutex_lock(&lock);
        memcpy(input, chunk, (size_t)n);
        pos = 0;
        end = (size_t)n;
        notify(&console, 0);
        int error = failed;
        pthread_mutex_unlock(&lock);
        if (error) break;
        fds[0].fd = kick[0];
    }
    // Route asynchronous errors through the sole Stop owner.
    if (!failed) report("console input", errno);
    failed = 1;
    kill(getpid(), SIGTERM);
    return NULL;
}
