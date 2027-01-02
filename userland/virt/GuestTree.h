// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: yzddmr6/onepluspad-2pro-macos dea5854b.
// Copyright (c) 2026, UniXNU-Gunyah contributors (adapted from TongHuaQWQ/UniXNU-Gunyah 2ee68bdc, vmm/uke_fdt.h)
// The guest's device tree: what Linux reads, and the gunyah-vm-config node from which the resource manager builds the machine. It
// fills in the interrupt controller and the doorbells itself.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define GUEST_RAM 0x80000000ull
#define GUEST_UART 0x09000000ull      // transmit only, for the kernel's earlycon
#define GUEST_VIRTIO 0x0a000000ull    // one page per device
#define GUEST_VIRTIO_SPI 16u          // of the first device
#define GUEST_BELL 10u                // doorbell label of the first device

struct tree {
    uint8_t *at;
    uint32_t cap, bytes, names;
    char strings[1024];
};
static inline void tree_word(struct tree *t, uint32_t v)
{
    if (t->bytes + 4 <= t->cap)
        for (int i = 0; i < 4; ++i)
            t->at[t->bytes + i] = (uint8_t)(v >> (24 - 8 * i));
    t->bytes += 4;
}
static inline void tree_raw(struct tree *t, const void *p, uint32_t n)
{
    const uint32_t padded = (n + 3) & ~3u;
    if (t->bytes + padded <= t->cap) {
        memset(t->at + t->bytes, 0, padded);
        memcpy(t->at + t->bytes, p, n);
    }
    t->bytes += padded;
}
static inline void tree_open(struct tree *t, const char *name)
{
    tree_word(t, 1);
    tree_raw(t, name, (uint32_t)strlen(name) + 1);
}
static inline void tree_close(struct tree *t) { tree_word(t, 2); }
static inline void tree_name(struct tree *t, const char *name, uint32_t bytes)
{
    uint32_t at = 0;
    while (at < t->names && strcmp(t->strings + at, name))
        at += (uint32_t)strlen(t->strings + at) + 1;
    if (at == t->names) {
        const uint32_t n = (uint32_t)strlen(name) + 1;
        if (at + n > sizeof t->strings) {
            t->bytes = t->cap + 1;
            return;
        }
        memcpy(t->strings + at, name, n);
        t->names += n;
    }
    tree_word(t, 3);
    tree_word(t, bytes);
    tree_word(t, at);
}
static inline void tree_string(struct tree *t, const char *name, const char *value)
{
    tree_name(t, name, (uint32_t)strlen(value) + 1);
    tree_raw(t, value, (uint32_t)strlen(value) + 1);
}
static inline void tree_cells(struct tree *t, const char *name, const uint32_t *cells, uint32_t n)
{
    tree_name(t, name, n * 4);
    for (uint32_t i = 0; i < n; ++i)
        tree_word(t, cells[i]);
}
#define CELLS(t, name, ...) \
    tree_cells(t, name, (const uint32_t[]){__VA_ARGS__}, sizeof((const uint32_t[]){__VA_ARGS__}) / 4)
#define FLAG(t, name) tree_name(t, name, 0)
#define WIDE(v) (uint32_t)((uint64_t)(v) >> 32), (uint32_t)(v)

// Named guests have two trees. RM sees the lent image, Linux sees only shared RAM.
enum { guest_seed_bytes = 32, guest_utc_digits = 10 };
#define GUEST_UTC_MIN 1704067200LL  // 2024-01-01 UTC
#define GUEST_UTC_MAX 4102444800LL  // 2100-01-01 UTC
enum { guest_seed_slot = 3, guest_share_slot = 4, guest_data_slot = 5 };

struct named_boot {
    uint64_t image, initrd, end;
    unsigned slots;   // Bit i enables MMIO slot i and its matching doorbell.
    const uint8_t *rng_seed;
    size_t rng_seed_len;
    const char *utc_seconds;
};

static inline int guest_valid_utc(const char *s)
{
    int64_t seconds = 0;
    for (unsigned i = 0; i < guest_utc_digits; ++i) {
        if (s[i] < '0' || s[i] > '9') return 0;
        seconds = seconds * 10 + (s[i] - '0');
    }
    return !s[guest_utc_digits] && seconds >= GUEST_UTC_MIN && seconds <= GUEST_UTC_MAX;
}

// The bytes written, or 0 on invalid chosen data or insufficient space.
static inline uint32_t build_tree(const struct named_boot *boot, uint8_t *out, uint32_t cap, uint64_t ram, uint64_t pool,
                                  uint32_t pool_label, unsigned cpus, unsigned devices, const char *command)
{
    const int rm = boot && !command;
    const uint64_t base = rm ? boot->image : GUEST_RAM;
    enum { gic = 1, bounce = 2, header = 40, reserve = 16 };
    struct tree t = {.at = out, .cap = cap, .bytes = header + reserve};
    char name[48];
    if ((boot && devices > 32) || cap < header + reserve)
        return 0;
    memset(out, 0, header + reserve);
    tree_open(&t, "");
    CELLS(&t, "#address-cells", 2);
    CELLS(&t, "#size-cells", 2);
    CELLS(&t, "interrupt-parent", gic);
    tree_string(&t, "compatible", "linux,dummy-virt");
    tree_open(&t, "memory");   // by this name the resource manager finds it
    tree_string(&t, "device_type", "memory");
    CELLS(&t, "reg", WIDE(base), WIDE(ram));
    tree_close(&t);
    tree_open(&t, "chosen");
    if (command) tree_string(&t, "bootargs", command);
    if (boot && !rm) {
        if (boot->rng_seed_len != (boot->rng_seed ? guest_seed_bytes : 0)) return 0;
        if (boot->utc_seconds && !guest_valid_utc(boot->utc_seconds)) return 0;
        if (boot->rng_seed) {
            tree_name(&t, "rng-seed", guest_seed_bytes);
            tree_raw(&t, boot->rng_seed, guest_seed_bytes);
        }
        if (boot->slots & (1u << guest_seed_slot)) tree_string(&t, "piano,seed-ro", "1");
        if (boot->slots & (1u << guest_share_slot)) tree_string(&t, "piano,share-ro", "1");
        if (boot->utc_seconds) tree_string(&t, "piano,utc-seconds", boot->utc_seconds);
        CELLS(&t, "linux,initrd-start", WIDE(boot->initrd));
        CELLS(&t, "linux,initrd-end", WIDE(boot->end));
    }
    tree_close(&t);
    tree_open(&t, "interrupt-controller");
    tree_string(&t, "compatible", "arm,gic-v3");
    FLAG(&t, "interrupt-controller");
    CELLS(&t, "#interrupt-cells", 3);
    CELLS(&t, "#address-cells", 0);
    // Gic::below(GUEST_VIRTIO, cpus), dev 95acd47e gunyah/src/lib.rs.
    if (boot) {
        // Four vCPUs place GICD at 0x09f70000 and GICR at [0x09f80000, 0x0a000000).
        uint32_t size = cpus * 0x20000, redist = GUEST_VIRTIO - size;
        CELLS(&t, "reg", 0, redist - 0x10000, 0, 0x10000, 0, redist, 0, size);
    }
    CELLS(&t, "phandle", gic);
    tree_close(&t);
    tree_open(&t, "cpus");
    CELLS(&t, "#address-cells", 1);
    CELLS(&t, "#size-cells", 0);
    for (unsigned i = 0; i < cpus; ++i) {
        snprintf(name, sizeof name, "cpu@%u", i);
        tree_open(&t, name);
        tree_string(&t, "device_type", "cpu");
        tree_string(&t, "compatible", "arm,armv8");
        tree_string(&t, "enable-method", "psci");
        CELLS(&t, "reg", i);
        tree_close(&t);
    }
    tree_close(&t);
    tree_open(&t, "timer");
    tree_string(&t, "compatible", "arm,armv8-timer");
    CELLS(&t, "interrupts", 1, 13, 0xf04, 1, 14, 0xf04, 1, 11, 0xf04, 1, 10, 0xf04);
    FLAG(&t, "always-on");
    tree_close(&t);
    tree_open(&t, "psci");
    tree_string(&t, "compatible", "arm,psci-1.0");
    tree_string(&t, "method", boot ? "smc" : "hvc");
    tree_close(&t);
    for (unsigned i = 0; !rm && i < devices; ++i) {
        if (boot && !(boot->slots & (1u << i))) continue;
        const uint64_t base = GUEST_VIRTIO + i * 0x1000ull;
        snprintf(name, sizeof name, "virtio_mmio@%llx", (unsigned long long)base);
        tree_open(&t, name);
        tree_string(&t, "compatible", "virtio,mmio");
        CELLS(&t, "reg", WIDE(base), WIDE(0x1000));
        CELLS(&t, "interrupts", 0, GUEST_VIRTIO_SPI + i, 1);
        if (!boot) CELLS(&t, "memory-region", bounce);
        FLAG(&t, "dma-coherent");
        tree_close(&t);
    }
    if (boot && !rm) goto finish;
    if (rm) goto config;
    tree_open(&t, "reserved-memory");
    CELLS(&t, "#address-cells", 2);
    CELLS(&t, "#size-cells", 2);
    FLAG(&t, "ranges");
    snprintf(name, sizeof name, "shm@%llx", (unsigned long long)(GUEST_RAM + ram));
    tree_open(&t, name);
    tree_string(&t, "compatible", "restricted-dma-pool");
    CELLS(&t, "reg", WIDE(GUEST_RAM + ram), WIDE(pool));
    CELLS(&t, "qcom,label", pool_label);
    CELLS(&t, "phandle", bounce);
    tree_close(&t);
    tree_close(&t);
config:
    tree_open(&t, "gunyah-vm-config");
    tree_string(&t, "image-name", "piano-virt");
    tree_string(&t, "vm-type", "aarch64-guest");
    tree_string(&t, "os-type", "linux");
    CELLS(&t, "kernel-entry-offset", 0, 0);
    tree_open(&t, "memory");
    CELLS(&t, "#address-cells", 2);
    CELLS(&t, "#size-cells", 2);
    CELLS(&t, "base-address", WIDE(base));
    CELLS(&t, "size-min", WIDE(ram));
    CELLS(&t, "size-max", WIDE(ram));
    tree_close(&t);
    tree_open(&t, "interrupts");
    CELLS(&t, "config", gic);
    tree_close(&t);
    tree_open(&t, "vcpus");
    tree_string(&t, "affinity", "proxy");
    tree_string(&t, "config", "/cpus");
    CELLS(&t, "sched-timeslice", 5000);
    CELLS(&t, "sched-priority", 0xffffffff);
    tree_close(&t);
    tree_open(&t, "vdevices");
    tree_string(&t, "generate", "/hypervisor");
    // dev 95acd47e gunyah/src/tree.rs, shm-ram names the shared parcel.
    if (rm) {
        tree_open(&t, "shm-ram");
        tree_string(&t, "vdevice-type", "shm");
        tree_string(&t, "generate", "/hypervisor/shm-ram");
        FLAG(&t, "peer-default");
        CELLS(&t, "dma_base", 0, 0);
        tree_open(&t, "memory");
        CELLS(&t, "label", pool_label);
        CELLS(&t, "#address-cells", 2);
        CELLS(&t, "base", WIDE(GUEST_RAM));
        tree_close(&t);
        tree_close(&t);
    }
    for (unsigned i = 0; i < devices; ++i) {
        if (boot && !(boot->slots & (1u << i))) continue;
        snprintf(name, sizeof name, "bell-%u", GUEST_BELL + i);
        tree_open(&t, name);
        tree_string(&t, "vdevice-type", "doorbell");
        snprintf(name, sizeof name, "/hypervisor/bell-%u", GUEST_BELL + i);
        tree_string(&t, "generate", name);
        CELLS(&t, "label", GUEST_BELL + i);
        FLAG(&t, "peer-default");
        FLAG(&t, "source-can-clear");
        CELLS(&t, "interrupts", 0, GUEST_VIRTIO_SPI + i, 1);
        tree_close(&t);
    }
    tree_close(&t);
    tree_close(&t);
finish:
    tree_close(&t);
    tree_word(&t, 9);
    const uint32_t structure = t.bytes - header - reserve, strings = t.bytes;
    tree_raw(&t, t.strings, t.names);
    if (t.bytes > cap)
        return 0;
    const uint32_t total = t.bytes;
    t.bytes = 0;
    const uint32_t words[] = {0xd00dfeed, total, header + reserve, strings, header, 17, 16, 0, t.names, structure};
    for (unsigned i = 0; i < sizeof words / sizeof *words; ++i)
        tree_word(&t, words[i]);
    return total;
}

static inline uint32_t guest_tree(uint8_t *out, uint32_t cap, uint64_t ram, uint64_t pool, uint32_t pool_label, unsigned cpus,
                                  unsigned devices, const char *command)
{
    return build_tree(NULL, out, cap, ram, pool, pool_label, cpus, devices, command);
}
