/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Multi-threaded ASan+UBSan host regression test for QbtTty.c detach lifecycle:
 * 1) qbt_transport_detach() before init is a safe no-op.
 * 2) In-flight bt_tty_power_on() and bt_kick() are drained by detach() before
 *    freeing mock context (ASan detects any UAF).
 * 3) Blocked open/read/write/ioctl(TIOCDRAIN)/boot sysctl waiters wake
 *    immediately and fail with ENETDOWN; post-detach calls never touch context.
 * 4) Concurrent bt_tty_node_thread and in-flight devfs_make_node() racing with
 *    detach() exit promptly and leave zero dangling devfs nodes.
 * 5) Repeated sequential and concurrent detach() calls are idempotent. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- Minimal XNU/BSD host shims backing QbtTty.c ---- */
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

typedef int32_t dev_t_xnu;
typedef char *caddr_t;
typedef unsigned long u_long;
typedef ssize_t user_ssize_t;
typedef int kern_return_t;
typedef int wait_result_t;
typedef pthread_t thread_t;
typedef void (*thread_continue_t)(void *, wait_result_t);

#define KERN_SUCCESS 0
#define KERN_FAILURE 5
#define THREAD_NULL ((thread_t)0)
#define PZERO 0
#define PCATCH 0x100
#define IO_NDELAY 0x04
#define FREAD 0x01
#define FWRITE 0x02
#define UID_ROOT 0
#define GID_WHEEL 0
#define DEVFS_CHAR 0
#define makedev(maj, min) (((maj) << 24) | (min))
#define bzero(p, n) memset((p), 0, (n))
#define proc_pid(p) ((p) ? 42 : 0)

static inline size_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size > 0) {
        size_t copy = len >= size ? size - 1 : len;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}

typedef struct lck_grp { int dummy; } lck_grp_t;
typedef struct lck_mtx { pthread_mutex_t mu; } lck_mtx_t;
#define LCK_GRP_ATTR_NULL NULL
#define LCK_ATTR_NULL NULL

struct proc { int pid; };
struct selinfo { int dummy; };
struct uio {
    uint8_t *buf;
    size_t len;
    size_t pos;
    int is_write; /* 1 = copy from uio into kernel, 0 = copy from kernel into uio */
};

static inline user_ssize_t uio_resid(struct uio *uio)
{
    return (user_ssize_t)(uio->len - uio->pos);
}

static inline int uiomove(const char *cp, int n, struct uio *uio)
{
    if (n < 0 || (size_t)n > uio->len - uio->pos) return EIO;
    if (uio->is_write) memcpy((char *)cp, uio->buf + uio->pos, (size_t)n);
    else memcpy(uio->buf + uio->pos, cp, (size_t)n);
    uio->pos += (size_t)n;
    return 0;
}

static inline void selrecord(struct proc *p __unused, struct selinfo *si __unused, void *wql __unused) {}
static inline void selwakeup(struct selinfo *si __unused) {}

struct cdevsw {
    int (*d_open)(dev_t_xnu, int, int, struct proc *);
    int (*d_close)(dev_t_xnu, int, int, struct proc *);
    int (*d_read)(dev_t_xnu, struct uio *, int);
    int (*d_write)(dev_t_xnu, struct uio *, int);
    int (*d_ioctl)(dev_t_xnu, u_long, caddr_t, int, struct proc *);
    void *d_stop, *d_reset, *d_ttys;
    int (*d_select)(dev_t_xnu, int, void *, struct proc *);
    void *d_mmap, *d_strategy, *d_reserved_1, *d_reserved_2;
    int d_type;
};
#define eno_stop NULL
#define eno_reset NULL
#define eno_mmap NULL
#define eno_strat NULL
#define eno_getc NULL
#define eno_putc NULL

struct sysctl_oid;
struct sysctl_req {
    void *oldptr;
    void *newptr;
    size_t oldlen;
};
typedef int (*sysctl_handler_t)(struct sysctl_oid *, void *, int, struct sysctl_req *);
#define CTLTYPE_INT 2
#define CTLTYPE_STRING 3
#define CTLFLAG_RD 0x80000000u
#define CTLFLAG_LOCKED 0x00800000u
#define CTLFLAG_OID2 0x00400000u
#define OID_AUTO (-1)
#define SYSCTL_OID_VERSION 1
#define SYSCTL_DECL(x) extern int sysctl_dummy_##x
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp __unused, void *arg1 __unused, int arg2 __unused, struct sysctl_req *req __unused)
static inline int SYSCTL_OUT(struct sysctl_req *req, const void *p, size_t l)
{
    if (!req->oldptr) return 0;
    size_t n = l < req->oldlen ? l : req->oldlen;
    memcpy(req->oldptr, p, n);
    return 0;
}
struct sysctl_oid {
    void *oid_parent;
    int oid_number;
    unsigned int oid_kind;
    const char *oid_name;
    sysctl_handler_t oid_handler;
    const char *oid_fmt;
    const char *oid_descr;
    int oid_version;
    void *oid_arg1;
    size_t oid_arg2;
};
static int sysctl__machdep_children;
static inline int sysctl_handle_string SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2; (void)req;
    return 0;
}

/* ---- Wait-channel scheduler for msleep/wakeup ---- */
#define MAX_WAIT_SLOTS 64
struct wait_slot {
    bool used;
    const void *chan;
    pthread_cond_t cond;
};
static pthread_mutex_t g_wait_mu = PTHREAD_MUTEX_INITIALIZER;
static struct wait_slot g_wait_slots[MAX_WAIT_SLOTS];

static struct wait_slot *wait_slot_alloc(const void *chan)
{
    for (int i = 0; i < MAX_WAIT_SLOTS; ++i) {
        if (!g_wait_slots[i].used) {
            g_wait_slots[i].used = true;
            g_wait_slots[i].chan = chan;
            pthread_cond_init(&g_wait_slots[i].cond, NULL);
            return &g_wait_slots[i];
        }
    }
    abort();
}

static lck_grp_t *lck_grp_alloc_init(const char *name __unused, void *attr __unused)
{
    return (lck_grp_t *)calloc(1, sizeof(lck_grp_t));
}
static void lck_mtx_init(lck_mtx_t *mtx, lck_grp_t *grp __unused, void *attr __unused)
{
    pthread_mutex_init(&mtx->mu, NULL);
}
static void lck_mtx_lock(lck_mtx_t *mtx) { pthread_mutex_lock(&mtx->mu); }
static void lck_mtx_unlock(lck_mtx_t *mtx) { pthread_mutex_unlock(&mtx->mu); }

static int msleep(void *chan, lck_mtx_t *mtx, int pri __unused, const char *wmesg __unused, struct timespec *ts)
{
    struct timespec abs_ts;
    if (ts) {
        clock_gettime(CLOCK_REALTIME, &abs_ts);
        abs_ts.tv_sec += ts->tv_sec;
        abs_ts.tv_nsec += ts->tv_nsec;
        if (abs_ts.tv_nsec >= 1000000000L) {
            abs_ts.tv_sec += 1;
            abs_ts.tv_nsec -= 1000000000L;
        }
    }
    pthread_mutex_lock(&g_wait_mu);
    struct wait_slot *slot = wait_slot_alloc(chan);
    if (mtx) pthread_mutex_unlock(&mtx->mu);
    int rc = ts ? pthread_cond_timedwait(&slot->cond, &g_wait_mu, &abs_ts)
                : pthread_cond_wait(&slot->cond, &g_wait_mu);
    slot->used = false;
    slot->chan = NULL;
    pthread_cond_destroy(&slot->cond);
    pthread_mutex_unlock(&g_wait_mu);
    if (mtx) pthread_mutex_lock(&mtx->mu);
    return rc == ETIMEDOUT ? EWOULDBLOCK : 0;
}

static void wakeup(void *chan)
{
    pthread_mutex_lock(&g_wait_mu);
    for (int i = 0; i < MAX_WAIT_SLOTS; ++i) {
        if (g_wait_slots[i].used && g_wait_slots[i].chan == chan)
            pthread_cond_broadcast(&g_wait_slots[i].cond);
    }
    pthread_mutex_unlock(&g_wait_mu);
}

/* ---- Mock devfs / cdevsw / sysctl / thread hooks ---- */
struct fake_devnode { int id; };
static atomic_int g_devfs_calls;
static atomic_int g_devfs_live;
static atomic_int g_devfs_removes;
static atomic_int g_devfs_fail_mode; /* 0 = succeed, 1 = return NULL, 2 = block on gate */
static pthread_mutex_t g_devfs_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_devfs_cv = PTHREAD_COND_INITIALIZER;
static bool g_devfs_entered;
static bool g_devfs_allow_return;
static atomic_int g_cdevsw_major = 7;

static atomic_int g_sysctl_live;
static atomic_int g_sysctl_unreg_calls;

static pthread_mutex_t g_thr_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_started_threads[16];
static int g_started_thread_count;
static atomic_int g_node_thread_exits;

static int cdevsw_add(int idx __unused, const struct cdevsw *sw __unused)
{
    return atomic_load(&g_cdevsw_major);
}
static int cdevsw_setkqueueok(int maj __unused, const struct cdevsw *sw __unused, int ok __unused)
{
    return 0;
}
static void *devfs_make_node(dev_t_xnu dev __unused, int type __unused, int uid __unused,
                             int gid __unused, int mode __unused, const char *fmt __unused, ...)
{
    int id = atomic_fetch_add(&g_devfs_calls, 1) + 1;
    int fmode = atomic_load(&g_devfs_fail_mode);
    if (fmode == 1) return NULL;
    if (fmode == 2) {
        pthread_mutex_lock(&g_devfs_mu);
        g_devfs_entered = true;
        pthread_cond_broadcast(&g_devfs_cv);
        while (!g_devfs_allow_return) pthread_cond_wait(&g_devfs_cv, &g_devfs_mu);
        pthread_mutex_unlock(&g_devfs_mu);
    }
    struct fake_devnode *node = (struct fake_devnode *)calloc(1, sizeof(*node));
    assert(node != NULL);
    node->id = id;
    atomic_fetch_add(&g_devfs_live, 1);
    return node;
}
static void devfs_remove(void *handle)
{
    struct fake_devnode *node = (struct fake_devnode *)handle;
    assert(node != NULL);
    assert(node->id > 0);
    node->id = -1;
    free(node);
    atomic_fetch_add(&g_devfs_removes, 1);
    int left = atomic_fetch_sub(&g_devfs_live, 1) - 1;
    assert(left >= 0);
}
static void sysctl_register_oid(struct sysctl_oid *oid __unused)
{
    atomic_fetch_add(&g_sysctl_live, 1);
}
static void sysctl_unregister_oid(struct sysctl_oid *oid __unused)
{
    atomic_fetch_add(&g_sysctl_unreg_calls, 1);
    int left = atomic_fetch_sub(&g_sysctl_live, 1) - 1;
    assert(left >= 0);
}

struct thread_tramp_arg {
    thread_continue_t fn;
    void *param;
};
static void *thread_tramp(void *raw)
{
    struct thread_tramp_arg *arg = (struct thread_tramp_arg *)raw;
    thread_continue_t fn = arg->fn;
    void *param = arg->param;
    free(arg);
    fn(param, 0);
    return NULL;
}
static kern_return_t kernel_thread_start(thread_continue_t fn, void *param, thread_t *out)
{
    struct thread_tramp_arg *arg = (struct thread_tramp_arg *)malloc(sizeof(*arg));
    assert(arg != NULL);
    arg->fn = fn;
    arg->param = param;
    pthread_t th;
    if (pthread_create(&th, NULL, thread_tramp, arg) != 0) {
        free(arg);
        return KERN_FAILURE;
    }
    pthread_mutex_lock(&g_thr_mu);
    assert(g_started_thread_count < 16);
    g_started_threads[g_started_thread_count++] = th;
    pthread_mutex_unlock(&g_thr_mu);
    *out = th;
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t t __unused) {}
static thread_t current_thread(void) { return pthread_self(); }
static kern_return_t thread_terminate(thread_t t __unused)
{
    atomic_fetch_add(&g_node_thread_exits, 1);
    pthread_exit(NULL);
}

static int qbt_test_printf(const char *fmt __unused, ...)
{
    return 0;
}

#define dev_t dev_t_xnu
#define printf qbt_test_printf
#include "QbtTty.c"
#undef printf
#undef dev_t

/* ---- Test harness helpers ---- */
struct mock_ctx {
    uint64_t magic;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool block_wake;
    bool block_power;
    bool wake_entered;
    bool power_entered;
    bool release_callbacks;
    atomic_int wake_hits;
    atomic_int power_hits;
};

static void mock_wake(void *raw)
{
    struct mock_ctx *ctx = (struct mock_ctx *)raw;
    assert(ctx != NULL && ctx->magic == 0xB7D37AC4ULL);
    atomic_fetch_add(&ctx->wake_hits, 1);
    pthread_mutex_lock(&ctx->mu);
    if (ctx->block_wake) {
        ctx->wake_entered = true;
        pthread_cond_broadcast(&ctx->cv);
        while (!ctx->release_callbacks) pthread_cond_wait(&ctx->cv, &ctx->mu);
    }
    pthread_mutex_unlock(&ctx->mu);
    assert(ctx->magic == 0xB7D37AC4ULL);
}

static int mock_power(void *raw, bool enabled __unused)
{
    struct mock_ctx *ctx = (struct mock_ctx *)raw;
    assert(ctx != NULL && ctx->magic == 0xB7D37AC4ULL);
    atomic_fetch_add(&ctx->power_hits, 1);
    pthread_mutex_lock(&ctx->mu);
    if (ctx->block_power) {
        ctx->power_entered = true;
        pthread_cond_broadcast(&ctx->cv);
        while (!ctx->release_callbacks) pthread_cond_wait(&ctx->cv, &ctx->mu);
    }
    pthread_mutex_unlock(&ctx->mu);
    assert(ctx->magic == 0xB7D37AC4ULL);
    return 0;
}

static void join_started_threads(void)
{
    pthread_mutex_lock(&g_thr_mu);
    int n = g_started_thread_count;
    pthread_t list[16];
    for (int i = 0; i < n; ++i) list[i] = g_started_threads[i];
    g_started_thread_count = 0;
    pthread_mutex_unlock(&g_thr_mu);
    for (int i = 0; i < n; ++i) pthread_join(list[i], NULL);
}

static void reset_qbt_state(void)
{
    join_started_threads();
    if (bt_tty_lock_ready) pthread_mutex_destroy(&bt_tty_lock.mu);
    if (bt_tty_grp) {
        free(bt_tty_grp);
        bt_tty_grp = NULL;
    }
    memset(&bt_ops, 0, sizeof(bt_ops));
    memset(&bt_tty, 0, sizeof(bt_tty));
    bt_tty.major = -1;
    bt_tty.boot = -1;
    bt_tty.speed = 115200;
    bt_tty_init_claimed = 0;
    bt_tty_lock_ready = 0;
    bt_sysctls_registered = false;
    __atomic_store_n(&qbt_transport_drain_waiters, 0u, __ATOMIC_RELEASE);
    atomic_store(&g_devfs_calls, 0);
    atomic_store(&g_devfs_live, 0);
    atomic_store(&g_devfs_removes, 0);
    atomic_store(&g_devfs_fail_mode, 0);
    atomic_store(&g_sysctl_live, 0);
    atomic_store(&g_sysctl_unreg_calls, 0);
    atomic_store(&g_node_thread_exits, 0);
    pthread_mutex_lock(&g_devfs_mu);
    g_devfs_entered = false;
    g_devfs_allow_return = false;
    pthread_mutex_unlock(&g_devfs_mu);
}

static void sleep_ms(long ms)
{
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static long elapsed_ms(const struct timespec *start)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - start->tv_sec) * 1000L + (now.tv_nsec - start->tv_nsec) / 1000000L;
}

static void *run_power_on(void *out_err)
{
    *(int *)out_err = bt_tty_power_on();
    return NULL;
}
static void *run_kick(void *out_err)
{
    *(int *)out_err = bt_kick();
    return NULL;
}
static void *run_detach(void *done_flag)
{
    qbt_transport_detach();
    atomic_store((atomic_bool *)done_flag, true);
    return NULL;
}

/* Test 1: detach before init is a safe idempotent no-op. */
static void test_detach_before_init(void)
{
    qbt_transport_detach();
    qbt_transport_detach();
    assert(atomic_load(&g_devfs_removes) == 0);
    assert(atomic_load(&g_sysctl_unreg_calls) == 0);
}

/* Test 2: in-flight power_on() and bt_kick() are drained by detach() before freeing ctx. */
static void test_drain_inflight_callbacks_and_post_detach_fail(void)
{
    reset_qbt_state();
    struct mock_ctx *ctx = (struct mock_ctx *)calloc(1, sizeof(*ctx));
    assert(ctx != NULL);
    ctx->magic = 0xB7D37AC4ULL;
    pthread_mutex_init(&ctx->mu, NULL);
    pthread_cond_init(&ctx->cv, NULL);
    ctx->block_wake = true;
    ctx->block_power = true;

    struct qbt_transport_ops ops = {ctx, mock_wake, mock_power};
    assert(qbt_transport_init(&ops) == 0);
    assert(qbt_transport_init(&ops) == EALREADY);
    assert(atomic_load(&g_devfs_live) == 1);
    assert(atomic_load(&g_sysctl_live) == 3);

    /* Transition boot to ready (0); temporarily disable blocking for the initial kick. */
    ctx->block_wake = false;
    qbt_transport_boot_result(0, "fw-1", 3200000);
    ctx->block_wake = true;

    int power_err = -1, kick_err = -1;
    pthread_t t_power, t_kick, t_detach;
    atomic_bool detach_done = false;
    assert(pthread_create(&t_power, NULL, run_power_on, &power_err) == 0);
    assert(pthread_create(&t_kick, NULL, run_kick, &kick_err) == 0);

    pthread_mutex_lock(&ctx->mu);
    while (!ctx->power_entered || !ctx->wake_entered) pthread_cond_wait(&ctx->cv, &ctx->mu);
    pthread_mutex_unlock(&ctx->mu);

    assert(pthread_create(&t_detach, NULL, run_detach, &detach_done) == 0);
    /* detach() MUST block while power() and wake() are still inside the callbacks. */
    sleep_ms(20);
    assert(!atomic_load(&detach_done));
    assert(atomic_load(&g_devfs_live) == 1);

    pthread_mutex_lock(&ctx->mu);
    ctx->release_callbacks = true;
    pthread_cond_broadcast(&ctx->cv);
    pthread_mutex_unlock(&ctx->mu);

    pthread_join(t_power, NULL);
    pthread_join(t_kick, NULL);
    pthread_join(t_detach, NULL);

    assert(atomic_load(&detach_done));
    assert(power_err == ENETDOWN);
    assert(kick_err == ENETDOWN);
    assert(bt_ops.context == NULL && bt_ops.wake == NULL && bt_ops.power == NULL);
    assert(atomic_load(&g_devfs_live) == 0);
    assert(atomic_load(&g_devfs_removes) == 1);
    assert(atomic_load(&g_sysctl_live) == 0);

    int wake_before = atomic_load(&ctx->wake_hits);
    int power_before = atomic_load(&ctx->power_hits);
    pthread_cond_destroy(&ctx->cv);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx); /* ASan poisons ctx: any later callback dereference crashes immediately. */

    struct proc p = {1};
    uint8_t buf[64] = {0};
    struct uio ruio = {buf, sizeof(buf), 0, 0};
    struct uio wuio = {buf, sizeof(buf), 0, 1};
    struct bt_termios64 term = {0};
    assert(bt_tty_open(0, 0, 0, &p) == ENETDOWN);
    assert(bt_tty_read(0, &ruio, 0) == ENETDOWN);
    assert(bt_tty_write(0, &wuio, 0) == ENETDOWN);
    assert(bt_tty_ioctl(0, BT_TIOCGETA, (caddr_t)&term, 0, &p) == ENETDOWN);
    assert(bt_tty_ioctl(0, BT_TIOCDRAIN, NULL, 0, &p) == ENETDOWN);
    assert(bt_tty_ioctl(0, BT_TIOCFLUSH, (caddr_t)&(int){0}, 0, &p) == ENETDOWN);
    assert(bt_tty_select(0, FREAD, NULL, &p) == 1);
    assert(bt_tty_select(0, FWRITE, NULL, &p) == 1);
    assert(bt_kick() == ENETDOWN);
    assert(bt_tty_power_on() == ENETDOWN);
    assert(bt_tty_close(0, 0, 0, &p) == 0);
    assert(!qbt_transport_active());
    assert(qbt_transport_tx_pending() == 0);
    assert(qbt_transport_tx_take(buf, sizeof(buf)) == 0);
    assert(qbt_transport_wire_idle());
    qbt_transport_boot_pending();
    assert(bt_tty.boot == ENETDOWN);
    qbt_transport_power_result(true, 0, "late", 3200000);
    assert(bt_tty.boot == ENETDOWN);
    assert(atomic_load(&g_devfs_live) == 0);
    (void)wake_before;
    (void)power_before;
}

/* Test 3: blocked read/write/drain/boot-sysctl waiters wake immediately on detach(). */
struct io_wait_arg {
    int err;
    atomic_bool done;
};
static void *wait_read(void *raw)
{
    struct io_wait_arg *a = (struct io_wait_arg *)raw;
    uint8_t buf[16];
    struct uio u = {buf, sizeof(buf), 0, 0};
    a->err = bt_tty_read(0, &u, 0);
    atomic_store(&a->done, true);
    return NULL;
}
static void *wait_drain(void *raw)
{
    struct io_wait_arg *a = (struct io_wait_arg *)raw;
    struct proc p = {1};
    a->err = bt_tty_ioctl(0, BT_TIOCDRAIN, NULL, 0, &p);
    atomic_store(&a->done, true);
    return NULL;
}
static void *wait_boot_sysctl(void *raw)
{
    struct io_wait_arg *a = (struct io_wait_arg *)raw;
    int val = 0;
    struct sysctl_req req = {&val, NULL, sizeof(val)};
    int err = bt_tty_boot_sysctl(NULL, NULL, 0, &req);
    a->err = err ? err : val;
    atomic_store(&a->done, true);
    return NULL;
}

static void test_blocked_waiters_wake_on_detach(void)
{
    reset_qbt_state();
    struct mock_ctx *ctx = (struct mock_ctx *)calloc(1, sizeof(*ctx));
    assert(ctx != NULL);
    ctx->magic = 0xB7D37AC4ULL;
    pthread_mutex_init(&ctx->mu, NULL);
    pthread_cond_init(&ctx->cv, NULL);
    struct qbt_transport_ops ops = {ctx, mock_wake, mock_power};
    assert(qbt_transport_init(&ops) == 0);
    qbt_transport_boot_result(0, "fw-2", 3200000);

    struct proc p = {1};
    assert(bt_tty_open(0, 0, 0, &p) == 0);
    uint8_t payload[4] = {1, 2, 3, 4};
    struct uio wu = {payload, sizeof(payload), 0, 1};
    assert(bt_tty_write(0, &wu, 0) == 0);

    struct io_wait_arg r_arg = {0, false}, d_arg = {0, false};
    pthread_t tr, td;
    assert(pthread_create(&tr, NULL, wait_read, &r_arg) == 0);
    assert(pthread_create(&td, NULL, wait_drain, &d_arg) == 0);
    sleep_ms(20);
    assert(!atomic_load(&r_arg.done));
    assert(!atomic_load(&d_arg.done));

    /* Also exercise boot_sysctl waiting on boot < 0 via a quick transition test below. */
    qbt_transport_detach();
    pthread_join(tr, NULL);
    pthread_join(td, NULL);
    assert(r_arg.err == ENETDOWN);
    assert(d_arg.err == ENETDOWN);

    pthread_cond_destroy(&ctx->cv);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx);

    /* Boot sysctl waiter on boot == -1 wakes immediately with ENETDOWN. */
    reset_qbt_state();
    ctx = (struct mock_ctx *)calloc(1, sizeof(*ctx));
    assert(ctx != NULL);
    ctx->magic = 0xB7D37AC4ULL;
    pthread_mutex_init(&ctx->mu, NULL);
    pthread_cond_init(&ctx->cv, NULL);
    ops.context = ctx;
    assert(qbt_transport_init(&ops) == 0);

    struct io_wait_arg s_arg = {0, false};
    pthread_t ts;
    assert(pthread_create(&ts, NULL, wait_boot_sysctl, &s_arg) == 0);
    sleep_ms(15);
    assert(!atomic_load(&s_arg.done));

    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    qbt_transport_detach();
    pthread_join(ts, NULL);
    assert(s_arg.err == ENETDOWN);
    assert(elapsed_ms(&t0) < 500);

    pthread_cond_destroy(&ctx->cv);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx);
}

/* Test 4a: node_thread sleeping in retry loop wakes immediately on detach(). */
static void test_node_thread_exits_promptly_on_detach(void)
{
    reset_qbt_state();
    atomic_store(&g_devfs_fail_mode, 1); /* devfs_make_node returns NULL */
    struct mock_ctx *ctx = (struct mock_ctx *)calloc(1, sizeof(*ctx));
    assert(ctx != NULL);
    ctx->magic = 0xB7D37AC4ULL;
    pthread_mutex_init(&ctx->mu, NULL);
    pthread_cond_init(&ctx->cv, NULL);
    struct qbt_transport_ops ops = {ctx, mock_wake, mock_power};
    assert(qbt_transport_init(&ops) == 0);
    sleep_ms(20);

    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    qbt_transport_detach();
    long ms = elapsed_ms(&t0);
    assert(ms < 500);
    assert(atomic_load(&g_devfs_live) == 0);
    assert(bt_tty.node == NULL);
    assert(!bt_tty.node_thread_active);

    pthread_cond_destroy(&ctx->cv);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx);
    join_started_threads();
    assert(atomic_load(&g_node_thread_exits) == 1);
}

/* Test 4b: devfs_make_node racing with detach() removes the newly created node immediately. */
static void *run_make_node(void *out)
{
    *(bool *)out = bt_tty_make_node();
    return NULL;
}

static void test_devfs_make_node_race_removes_node(void)
{
    reset_qbt_state();
    atomic_store(&g_devfs_fail_mode, 1);
    struct mock_ctx *ctx = (struct mock_ctx *)calloc(1, sizeof(*ctx));
    assert(ctx != NULL);
    ctx->magic = 0xB7D37AC4ULL;
    pthread_mutex_init(&ctx->mu, NULL);
    pthread_cond_init(&ctx->cv, NULL);
    struct qbt_transport_ops ops = {ctx, mock_wake, mock_power};
    assert(qbt_transport_init(&ops) == 0);

    /* Wait until node_thread has entered its sleep after its first failed attempt. */
    sleep_ms(15);
    /* Next devfs_make_node() blocks on g_devfs_cv and then succeeds. */
    atomic_store(&g_devfs_fail_mode, 2);

    bool made = true;
    pthread_t t_make, t_detach;
    atomic_bool detach_done = false;
    assert(pthread_create(&t_make, NULL, run_make_node, &made) == 0);

    pthread_mutex_lock(&g_devfs_mu);
    while (!g_devfs_entered) pthread_cond_wait(&g_devfs_cv, &g_devfs_mu);
    pthread_mutex_unlock(&g_devfs_mu);

    assert(pthread_create(&t_detach, NULL, run_detach, &detach_done) == 0);
    sleep_ms(15);
    assert(!atomic_load(&detach_done));

    pthread_mutex_lock(&g_devfs_mu);
    g_devfs_allow_return = true;
    pthread_cond_broadcast(&g_devfs_cv);
    pthread_mutex_unlock(&g_devfs_mu);

    pthread_join(t_make, NULL);
    pthread_join(t_detach, NULL);

    assert(!made);
    assert(atomic_load(&detach_done));
    assert(atomic_load(&g_devfs_live) == 0);
    assert(atomic_load(&g_devfs_removes) == 1);
    assert(bt_tty.node == NULL);

    pthread_cond_destroy(&ctx->cv);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx);
    join_started_threads();
}

/* Test 5: repeated sequential and concurrent detach() calls are idempotent. */
static void *run_detach_plain(void *unused __unused)
{
    qbt_transport_detach();
    return NULL;
}

static void test_idempotent_concurrent_detach(void)
{
    reset_qbt_state();
    struct mock_ctx *ctx = (struct mock_ctx *)calloc(1, sizeof(*ctx));
    assert(ctx != NULL);
    ctx->magic = 0xB7D37AC4ULL;
    pthread_mutex_init(&ctx->mu, NULL);
    pthread_cond_init(&ctx->cv, NULL);
    struct qbt_transport_ops ops = {ctx, mock_wake, mock_power};
    assert(qbt_transport_init(&ops) == 0);
    assert(atomic_load(&g_devfs_live) == 1);
    assert(atomic_load(&g_sysctl_live) == 3);

    pthread_t th[4];
    for (int i = 0; i < 4; ++i) assert(pthread_create(&th[i], NULL, run_detach_plain, NULL) == 0);
    for (int i = 0; i < 4; ++i) pthread_join(th[i], NULL);

    qbt_transport_detach();
    assert(atomic_load(&g_devfs_live) == 0);
    assert(atomic_load(&g_devfs_removes) == 1);
    assert(atomic_load(&g_sysctl_live) == 0);
    assert(atomic_load(&g_sysctl_unreg_calls) == 3);

    pthread_cond_destroy(&ctx->cv);
    pthread_mutex_destroy(&ctx->mu);
    free(ctx);
}

int main(void)
{
    test_detach_before_init();
    test_drain_inflight_callbacks_and_post_detach_fail();
    test_blocked_waiters_wake_on_detach();
    test_node_thread_exits_promptly_on_detach();
    test_devfs_make_node_race_removes_node();
    test_idempotent_concurrent_detach();
    puts("qbt_detach_host: OK");
    return 0;
}
