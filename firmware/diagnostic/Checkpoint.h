// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef DIAGNOSTIC_CHECKPOINT_H
#define DIAGNOSTIC_CHECKPOINT_H
typedef __UINT64_TYPE__ diag_u64;
typedef __UINT32_TYPE__ diag_u32;
typedef __UINT8_TYPE__ diag_u8;

struct mailbox {
    diag_u64 base;
    diag_u32 size;
    diag_u32 written;
    diag_u64 armed_at;
};

static inline void clean(const volatile void *p)
{
#if defined(__aarch64__)
    __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
#else
    (void)p;
#endif
}

static inline void diag_dsb(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__GNUC__) || defined(__clang__)
    __sync_synchronize();
#endif
}

static inline void checkpoint(struct mailbox *box, const char *message)
{
    if (!box || !box->base || box->size < 12u || !message) {
        return;
    }
    // Linux persistent_ram_buffer: DBGC, next byte, valid length, data.
    volatile diag_u32 *header = (volatile diag_u32 *)(__UINTPTR_TYPE__)box->base;
    volatile diag_u8 *data = (volatile diag_u8 *)(header + 3);
    diag_u32 cap = box->size - 12u;
    if (box->written > cap) {
        box->written = cap;
    }
    for (; *message && box->written < cap; ++message) {
        data[box->written] = (diag_u8)*message;
        clean(data + box->written++);
    }
    diag_dsb();
    header[0] = 0x43474244;
    header[1] = box->written;
    header[2] = box->written;
    clean(header);
    diag_dsb();
}

static inline diag_u64 counter(void)
{
    diag_u64 value;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(value));
    return value;
}

static inline diag_u64 frequency(void)
{
    diag_u64 value;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(value));
    return value;
}

__attribute__((noreturn)) static inline void system_reset(void)
{
    register diag_u64 call __asm__("x0") = 0x84000009;
    __asm__ volatile("dsb sy; smc #0" : "+r"(call) :: "memory");
    for (;;) __asm__ volatile("wfi");
}
#endif
