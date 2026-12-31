// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run each case in a fresh session with a real controlling terminal.
#include <assert.h>
#include <stdlib.h>
#include <pthread.h>
#include <poll.h>
#include <unistd.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
static int test_poll(struct pollfd *, nfds_t, int);
static int set_attrs(int, int, const struct termios *);
static int spawn(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static ssize_t input_read(int, void *, size_t);
#define tcsetattr set_attrs
#define pthread_create spawn
#define poll test_poll
#define read input_read
#define main launch
#include "../gunyah/linux.c"
#undef main
#undef poll
#undef read
#undef pthread_create
#undef tcsetattr

static const char *test;
#define CASE(s) (!strcmp(test, s))
static int master, opened, stops, sets, injected;
static struct termios original;

static int test_poll(struct pollfd *fds, nfds_t n, int timeout)
{
    if (CASE("full") && n == 2 && fds[0].fd == STDOUT_FILENO && !injected) {
        injected = 1;
        assert(!kill(getpid(), SIGTERM));
    }
    return poll(fds, n, timeout);
}

static int set_attrs(int fd, int when, const struct termios *attrs)
{
    int rc = tcsetattr(fd, when, attrs);
    assert(!rc);
    if (++sets == 1 && CASE("partial")) {
        errno = EIO;
        return -1;
    }
    return rc;
}

static int spawn(pthread_t *thread, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    if (fn == receive && CASE("reader")) {
        assert(fcntl(0, F_GETFL) & O_NONBLOCK);
        injected = 1;
        return EAGAIN;
    }
    return pthread_create(thread, attr, fn, arg);
}

static ssize_t input_read(int fd, void *buf, size_t len)
{
    if (!fd && CASE("eof")) {
        injected = 1;
        return 0;
    }
    return read(fd, buf, len);
}

static void unchanged(void)
{
    struct termios now;
    assert(!tcgetattr(0, &now));
    assert((now.c_lflag & ECHO) == (original.c_lflag & ECHO));
    assert((now.c_lflag & ISIG) == (original.c_lflag & ISIG));
    assert(now.c_lflag == original.c_lflag && now.c_iflag == original.c_iflag);
    assert(now.c_oflag == original.c_oflag && now.c_cflag == original.c_cflag);
    assert(cfgetispeed(&now) == cfgetispeed(&original) && cfgetospeed(&now) == cfgetospeed(&original));
    assert(!memcmp(now.c_cc, original.c_cc, sizeof now.c_cc));
}

int gh_open(uint32_t *c) { *c = ++opened; return 0; }
int gh_stop(uint32_t c) { assert(c == 1); ++stops; return 0; }
int gh_close(uint32_t c) { assert(c == 1); return 0; }
int gh_ring(uint32_t c, uint32_t label) { (void)c; (void)label; abort(); }
int gh_create(uint32_t c, uint64_t size, uint64_t addr)
{
    assert(c == 1);
    return mmap((void *)addr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0) != (void *)addr;
}
int gh_start(uint32_t c, const void *p, size_t n, uint64_t *cpus)
{
    assert(c == 1 && p && n);
    *cpus = 1;
    return 0;
}

static uint64_t mmio(uint32_t at, unsigned width)
{
    struct Sm8750GunyahEvent e = {kSm8750GunyahEventRead, GUEST_VIRTIO + at, width, 0};
    assert(access_console(&e));
    return e.value;
}

static void window(unsigned cols, unsigned rows)
{
    struct winsize ws = {.ws_col = cols, .ws_row = rows};
    assert(!ioctl(0, TIOCSWINSZ, &ws));
}

static void check_size(void)
{
    assert(mmio(0x10, 4) == 1 && mmio(0xfc, 4) == 1);
    assert(mmio(0x100, 2) == 132 && mmio(0x102, 2) == 43);
    assert(mmio(0x100, 4) == (43u << 16 | 132));
    struct Sm8750GunyahEvent invalid[] = {
        {kSm8750GunyahEventWrite, GUEST_VIRTIO + 0x70, 2, 4},
        {kSm8750GunyahEventWrite, GUEST_VIRTIO + 0x70, 1, 4},
        {kSm8750GunyahEventWrite, GUEST_VIRTIO + 0x70, 8, 4},
        {kSm8750GunyahEventWrite, GUEST_VIRTIO + 0x72, 4, 4},
        {kSm8750GunyahEventWrite, GUEST_VIRTIO + 0x100, 2, 0},
        {kSm8750GunyahEventRead, GUEST_VIRTIO + 0xfc, 2, 0},
        {kSm8750GunyahEventRead, GUEST_VIRTIO + 0x100, 1, 0},
        {kSm8750GunyahEventRead, GUEST_VIRTIO + 0x101, 2, 0},
        {kSm8750GunyahEventRead, GUEST_VIRTIO + 0x102, 4, 0},
        {kSm8750GunyahEventRead, GUEST_VIRTIO + 0x100, 8, 0},
    };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        assert(!access_console(&invalid[i]));
    assert(!mmio(0x70, 4));
    read_console_size();
    window(0, 25);
    read_console_size();
    window(80, 0);
    read_console_size();
    assert(mmio(0xfc, 4) == 1 && mmio(0x100, 4) == (43u << 16 | 132));
    window(300, 50);
    read_console_size();
    assert(mmio(0xfc, 4) == 2);
    assert(mmio(0x100, 2) == 300 && mmio(0x102, 2) == 50);
}

int gh_run(uint32_t c, uint32_t cpu, struct Sm8750GunyahEvent *e)
{
    assert(c == 1 && !cpu && hvc);
    assert((fcntl(0, F_GETFL) & O_NONBLOCK) && (fcntl(1, F_GETFL) & O_NONBLOCK));
    if (CASE("default") || CASE("nonblock"))
        assert(!mmio(0x10, 4) && !mmio(0xfc, 4) && !mmio(0x100, 4));
    if (CASE("off")) check_size();
    if (CASE("default")) unchanged();
    else {
        struct termios active;
        assert(!tcgetattr(0, &active));
        assert(!(active.c_lflag & (ICANON | ECHO)));
        if (CASE("bytes")) {
            const unsigned char bytes[] = {3, 0, 4, 13, 10, 17, 19, 26, 28, 127, 128, 255};
            assert(write(master, bytes, sizeof bytes) == sizeof bytes);
            for (int i = 0; i < 500 && !finished; i++) {
                pthread_mutex_lock(&lock);
                int got = end != 0;
                pthread_mutex_unlock(&lock);
                if (got) break;
                usleep(1000);
            }
            pthread_mutex_lock(&lock);
            assert(end == sizeof bytes && !memcmp(input, bytes, sizeof bytes));
            pthread_mutex_unlock(&lock);
            assert(transmit(bytes, sizeof bytes));
            unsigned char echo[sizeof bytes];
            assert(read(master, echo, sizeof echo) == sizeof echo && !memcmp(bytes, echo, sizeof echo));
        } else if (!CASE("off") && !CASE("nonblock")) {
            if (CASE("eof")) assert(write(master, "x", 1) == 1);
            else {
                if (CASE("full")) {
                    char fill[4096] = {0};
                    while (write(1, fill, sizeof fill) > 0) {}
                    assert(errno == EAGAIN);
                    static const uint8_t more[65536];
                    assert(!transmit(more, sizeof more));
                } else {
                    int sig = CASE("hup") ? SIGHUP : CASE("job") ? SIGTSTP : CASE("int") ? SIGINT : SIGTERM;
                    assert(!kill(getpid(), sig));
                }
            }
            struct pollfd wake = {wakeup[0], POLLIN, 0};
            assert(poll(&wake, 1, 1000) == 1 && (wake.revents & POLLHUP));
        }
    }
    e->event = kSm8750GunyahEventExit;
    e->value = kSm8750GunyahExitOff;
    return 0;
}

static void caught(int sig) { (void)sig; abort(); }

static void exercise(void)
{
    int slave;
    assert(setsid() > 0 && !openpty(&master, &slave, NULL, NULL, NULL));
    assert(!ioctl(slave, TIOCSCTTY, 0) && !tcsetpgrp(slave, getpgrp()));
    assert(dup2(slave, 0) == 0);
    if (CASE("off") || CASE("default")) window(132, 43);
    if (CASE("nonblock")) window(0, 24);
    int out = CASE("shared") ? slave : open(ttyname(slave), O_RDWR | O_NOCTTY);
    int other;
    if (CASE("split")) assert(!openpty(&other, &out, NULL, NULL, NULL));
    if (CASE("pipe")) {
        int fds[2];
        assert(!pipe(fds));
        out = fds[1];
    }
    assert(dup2(out, 1) == 1);
    assert(!tcgetattr(0, &original));
    original.c_lflag |= ECHO | ISIG | ICANON;
    original.c_iflag |= ICRNL | IXON | IXOFF | ISTRIP;
    original.c_cc[VMIN] = 5;
    original.c_cc[VTIME] = 7;
    if (CASE("nonblock")) {
        original.c_lflag &= ~(ECHO | ISIG);
        assert(!fcntl(0, F_SETFL, O_NONBLOCK));
    }
    assert(!tcsetattr(0, TCSANOW, &original) && !tcgetattr(0, &original));
    int in_flags = fcntl(0, F_GETFL), out_flags = fcntl(1, F_GETFL);
    sigset_t before, after;
    sigemptyset(&before);
    sigaddset(&before, SIGUSR2);
    assert(!pthread_sigmask(SIG_SETMASK, &before, NULL));
    assert(signal(SIGPIPE, caught) != SIG_ERR);
    if (CASE("background")) {
        pid_t child = fork();
        assert(child >= 0);
        if (child) {
            int status;
            assert(waitpid(child, &status, 0) == child && status == 0);
            return;
        }
        assert(!setpgid(0, 0));
    }
    char *args[] = {"gh-linux", "Image", "initrd", CASE("default") ? "--console" : "--raw-console", NULL};
    int rc = launch(4, args);
    unchanged();
    assert(fcntl(0, F_GETFL) == in_flags);
    assert(fcntl(1, F_GETFL) == out_flags);
    int rejected = CASE("background") || CASE("split") || CASE("pipe");
    assert(opened == !rejected && stops == !rejected);
    assert(sets == (rejected || CASE("default") ? 0 : 2));
    assert(injected == (CASE("reader") || CASE("eof") || CASE("full")));
    assert(rc == !(CASE("off") || CASE("bytes") || CASE("nonblock") || CASE("default")));
    if (!CASE("default")) {
        assert(!pthread_sigmask(SIG_SETMASK, NULL, &after));
        for (int sig = 1; sig < NSIG; sig++)
            assert(sigismember(&before, sig) == sigismember(&after, sig));
        assert(signal(SIGPIPE, SIG_DFL) == caught);
    }
    if (CASE("hup")) assert(termination_signal == SIGHUP);
    if (CASE("term") || CASE("full") || CASE("shared")) assert(termination_signal == SIGTERM);
    if (CASE("job")) assert(termination_signal == SIGTSTP);
    if (CASE("int")) assert(termination_signal == SIGINT);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    test = argv[1];
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        alarm(3);
        exercise();
        _exit(0);
    }
    int status;
    assert(waitpid(child, &status, 0) == child && status == 0);
    return 0;
}
