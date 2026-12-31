// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run each case in a fresh session with a real controlling terminal.
#include <assert.h>
#include <stdlib.h>
#include <signal.h>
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
#define pthread_kill(thread, sig) (assert((sig) != SIGWINCH), pthread_kill(thread, sig))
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
#undef pthread_kill

static const char *test;
#define CASE(s) (!strcmp(test, s))
static int master, opened, stops, sets, injected;
static struct termios original;
static atomic_int winches, rings, polling;
static int watched;

static void window(unsigned, unsigned);
static void startup_resize(void);

static int test_poll(struct pollfd *fds, nfds_t n, int timeout)
{
    if (n == 1 && fds[0].fd == resize_pipe[0]) {
        sigset_t mask;
        assert(!pthread_sigmask(SIG_SETMASK, NULL, &mask) && !sigismember(&mask, SIGWINCH));
        polling = 1;
    }
    if (CASE("full") && n == 2 && fds[0].fd == STDOUT_FILENO && !injected) {
        injected = 1;
        window(196, 56);
        for (int i = 0; i < 500 && !winches; ++i) usleep(1000);
        assert(winches && !finished);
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
    if (fn == watch_size) {
        watched = 1;
        if (CASE("startup")) startup_resize();
        for (int i = 0; i < 2; ++i) {
            assert(fcntl(resize_pipe[i], F_GETFD) == FD_CLOEXEC);
            assert(fcntl(resize_pipe[i], F_GETFL) & O_NONBLOCK);
        }
    }
    if (fn == watch_size && CASE("watcher")) {
        injected = 1;
        return EAGAIN;
    }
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
    ssize_t n = read(fd, buf, len);
    if (n > 0 && fd == resize_pipe[0] && memchr(buf, 'r', n)) ++winches;
    return n;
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
int gh_ring(uint32_t c, uint32_t label)
{
    assert((CASE("off") || CASE("startup")) && c == 1 && label == GUEST_BELL);
    ++rings;
    return 0;
}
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

static void store_mmio(uint32_t at, uint32_t value)
{
    struct Sm8750GunyahEvent e = {kSm8750GunyahEventWrite, GUEST_VIRTIO + at, 4, value};
    assert(access_console(&e));
}

static void negotiate(unsigned size)
{
    store_mmio(0x20, size);
    store_mmio(0x24, 1);
    store_mmio(0x20, VIRTIO_REQUIRED >> 32);
    store_mmio(0x70, 3 | VIRTIO_FEATURES_OK);
    assert(mmio(0x70, 4) == (3 | VIRTIO_FEATURES_OK));
}

static void startup_resize(void)
{
    assert(mmio(0x100, 4) == (43u << 16 | 132) && mmio(0xfc, 4) == 1);
    negotiate(1);
    store_mmio(0x70, 3 | VIRTIO_FEATURES_OK | VIRTIO_DRIVER_OK);
    assert(!rings && !mmio(0x60, 4));
    window(144, 48);
    // Model XNU leaving WINCH pending on the blocked launcher.
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGWINCH);
    int sig;
    assert(!sigwait(&set, &sig) && sig == SIGWINCH);
    assert(!pthread_kill(pthread_self(), SIGWINCH));
}

static void await_size(unsigned cols, unsigned rows)
{
    for (int i = 0; i < 500 && !finished; ++i) {
        if (mmio(0x100, 4) == (rows << 16 | cols)) return;
        usleep(1000);
    }
    abort();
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
    unsigned ready = 3 | VIRTIO_FEATURES_OK | VIRTIO_DRIVER_OK;
    negotiate(1);
    window(0, 25);
    window(80, 0);
    window(300, 50);
    await_size(300, 50);
    assert(mmio(0xfc, 4) == 2 && !rings && !mmio(0x60, 4));
    store_mmio(0x70, ready);
    assert(mmio(0x60, 4) == VIRTIO_INT_CONFIG && rings == 1);
    store_mmio(0x64, VIRTIO_INT_CONFIG);
    pthread_mutex_lock(&lock);
    virtio_raise(&console, VIRTIO_INT_USED);
    pthread_mutex_unlock(&lock);
    for (unsigned i = 1; i <= 128; ++i) window(300 + i, 50 + i);
    assert(!kill(getpid(), SIGWINCH));
    await_size(428, 178);
    assert(winches);
    assert(mmio(0xfc, 4) > 2 && rings == 3);
    assert(mmio(0x60, 4) == (VIRTIO_INT_USED | VIRTIO_INT_CONFIG));
    store_mmio(0x64, VIRTIO_INT_CONFIG);
    assert(mmio(0x60, 4) == VIRTIO_INT_USED);
    window(155, 32);
    await_size(155, 32);
    store_mmio(0x64, VIRTIO_INT_USED);
    assert(mmio(0x60, 4) == VIRTIO_INT_CONFIG && rings == 4);
    store_mmio(0x70, 0);
    assert(!mmio(0x60, 4) && !mmio(0x70, 4));
    await_size(155, 32);
    negotiate(0);
    store_mmio(0x70, ready);
    window(81, 24);
    await_size(81, 24);
    assert(!mmio(0x60, 4) && rings == 4);
    store_mmio(0x70, 0);
    negotiate(1);
    store_mmio(0x70, ready);
    assert(!mmio(0x60, 4));
    window(82, 25);
    await_size(82, 25);
    assert(mmio(0x60, 4) == VIRTIO_INT_CONFIG && rings == 5);
    window(83, 26); // Exit with a possible resize still in flight.
}

int gh_run(uint32_t c, uint32_t cpu, struct Sm8750GunyahEvent *e)
{
    assert(c == 1 && !cpu && hvc);
    assert((fcntl(0, F_GETFL) & O_NONBLOCK) && (fcntl(1, F_GETFL) & O_NONBLOCK));
    if (CASE("default") || CASE("nonblock"))
        assert(!mmio(0x10, 4) && !mmio(0xfc, 4) && !mmio(0x100, 4));
    if (CASE("off")) check_size();
    if (CASE("default")) {
        window(100, 30);
        assert(!mmio(0xfc, 4) && !mmio(0x100, 4) && !winches);
        unchanged();
    }
    else {
        struct termios active;
        assert(!tcgetattr(0, &active));
        assert(!(active.c_lflag & (ICANON | ECHO)));
        if (CASE("bytes") || CASE("startup") || CASE("full")) {
            // Let the watcher finish its initial refresh before TX can hold lock.
            for (int i = 0; i < 500 && !polling; ++i) usleep(1000);
            assert(polling && !winches);
        }
        if (CASE("startup")) {
            assert(mmio(0x100, 4) == (48u << 16 | 144));
            assert(mmio(0xfc, 4) == 2 && rings == 1 && mmio(0x60, 4) == VIRTIO_INT_CONFIG);
        } else if (CASE("bytes")) {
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
                    // Swap in a real pipe after the raw foreground check.
                    int saved = dup(1), fds[2];
                    assert(saved >= 0 && !pipe(fds) && dup2(fds[1], 1) == 1);
                    assert(!fcntl(1, F_SETFL, O_NONBLOCK));
                    char fill[4096] = {0};
                    while (write(1, fill, sizeof fill) > 0) {}
                    assert(errno == EAGAIN);
                    static const uint8_t more[65536];
                    pthread_mutex_lock(&lock); // Same as console TX.
                    assert(!transmit(more, sizeof more));
                    pthread_mutex_unlock(&lock);
                    assert(dup2(saved, 1) == 1);
                    close(saved);
                    close(fds[0]);
                    close(fds[1]);
                } else {
                    window(140, 46);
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
    if (CASE("off") || CASE("startup") || CASE("default")) window(132, 43);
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
    if (CASE("off") || CASE("startup")) sigaddset(&before, SIGWINCH);
    assert(!pthread_sigmask(SIG_SETMASK, &before, NULL));
    struct sigaction prior = {.sa_handler = caught}, current;
    sigemptyset(&prior.sa_mask);
    sigaddset(&prior.sa_mask, SIGUSR2);
    if (!CASE("default")) assert(!sigaction(SIGWINCH, &prior, NULL));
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
    if (!CASE("default")) {
        assert(!sigaction(SIGWINCH, NULL, &current));
        assert(current.sa_handler == caught && sigismember(&current.sa_mask, SIGUSR2));
        assert(!(current.sa_flags & SA_RESTART));
    }
    if (CASE("bytes")) assert(watched && !winches);
    if (watched) {
        assert(resize_fd == -1);
        for (int i = 0; i < 2; ++i)
            assert(fcntl(resize_pipe[i], F_GETFD) == -1 && errno == EBADF);
    }
    unchanged();
    assert(fcntl(0, F_GETFL) == in_flags);
    assert(fcntl(1, F_GETFL) == out_flags);
    int rejected = CASE("background") || CASE("split") || CASE("pipe");
    assert(opened == !rejected && stops == !rejected);
    assert(sets == (rejected || CASE("default") ? 0 : 2));
    assert(injected == (CASE("watcher") || CASE("reader") || CASE("eof") || CASE("full")));
    assert(rc == !(CASE("off") || CASE("startup") || CASE("bytes") || CASE("nonblock") || CASE("default")));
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
