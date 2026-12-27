// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host coverage of the piano EFI-stub handoff. Fixtures contain synthetic values only.
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../LinuxFdtTransplant.h"

extern int fdt_create_empty_tree(void *, int);
extern const void *fdt_getprop(const void *, int, const char *, int *);
extern int fdt_path_offset(const void *, const char *);
extern int fdt_add_mem_rsv(void *, uint64_t, uint64_t);
extern int fdt_get_mem_rsv(const void *, int, uint64_t *, uint64_t *);
extern int fdt_check_full(const void *, size_t);
extern int fdt_pack(void *);

static _Alignas(8) uint8_t abl[16384], dst[16384];
static const char key[] = "piano,abl-bootargs";

static void empty(void)
{
    assert(fdt_create_empty_tree(abl, sizeof(abl)) == 0);
    assert(fdt_create_empty_tree(dst, sizeof(dst)) == 0);
}

static void check(const char *path, const char *name, const void *value, int size)
{
    int node = fdt_path_offset(dst, path), len = 0;
    assert(node >= 0);
    const void *p = fdt_getprop(dst, node, name, &len);
    if (!value) assert(!p);
    else assert(p && len == size && !memcmp(value, p, size));
}

static void test_piano_handoff(void)
{
    static const char args[] = "androidboot.slot_suffix=_a androidboot.vbmeta.device_state=unlocked";
    static const char linux_args[] = "cpuidle.off=1";
    static const uint8_t reg[16] = {0,0,0,0, 0x9c,0xb0,0,0, 0,0,0,0, 0,0x70,0,0};
    static const uint8_t vmid[] = {0,0,0,3};
    static const uint8_t mask[] = {0,0,0,6};
    empty();
    int chosen = fdt_add_subnode(abl, 0, "chosen");
    assert(fdt_setprop(abl, chosen, "bootargs", args, sizeof(args)) == 0);
    int hv = fdt_add_subnode(abl, 0, "hypervisor");
    assert(fdt_add_subnode(abl, hv, "qcom,gh-watchdog") >= 0);
    assert(fdt_add_subnode(abl, hv, "qcom,resource-manager-rpc@10") >= 0);
    int vm = fdt_add_subnode(abl, hv, "qcom,gunyah-vm");
    assert(fdt_setprop(abl, vm, "qcom,vmid", vmid, sizeof(vmid)) == 0);
    assert(fdt_setprop(abl, vm, "phandle", vmid, sizeof(vmid)) == 0);
    assert(fdt_add_subnode(abl, 0, "memory@81960000") >= 0);
    assert(fdt_add_subnode(abl, 0, "memory@880000000") >= 0);
    assert(fdt_add_subnode(abl, 0, "ddr-regions") >= 0);
    assert(fdt_add_mem_rsv(dst, 0x81cf6000, 0x1000) == 0);
    int reserved = fdt_add_subnode(dst, 0, "reserved-memory");
    int ramoops = fdt_add_subnode(dst, reserved, "ramoops@9cb00000");
    assert(fdt_setprop(dst, ramoops, "reg", reg, sizeof(reg)) == 0);
    assert(fdt_add_subnode(dst, reserved, "framebuffer@fc800000") >= 0);
    chosen = fdt_add_subnode(dst, 0, "chosen");
    assert(fdt_setprop(dst, chosen, "bootargs", linux_args, sizeof(linux_args)) == 0);
    assert(fdt_setprop(dst, chosen, key, "old", 4) == 0);
    assert(linux_fdt_transplant(abl, dst) == 0);
    assert(linux_fdt_set_installed_os(dst, 6) == 0);
    assert(fdt_check_full(dst, sizeof(dst)) == 0);
    check("/chosen", key, args, sizeof(args));
    check("/chosen", "bootargs", linux_args, sizeof(linux_args));
    check("/chosen", "piano,installed-os", mask, sizeof(mask));
    check("/reserved-memory/ramoops@9cb00000", "reg", reg, sizeof(reg));
    check("/hypervisor/qcom,gunyah-vm", "phandle", NULL, 0);
    check("/hypervisor/qcom,gunyah-vm", "qcom,vmid", vmid, sizeof(vmid));
    assert(fdt_path_offset(dst, "/hypervisor/qcom,gh-watchdog") >= 0);
    assert(fdt_path_offset(dst, "/hypervisor/qcom,resource-manager-rpc@10") >= 0);
    assert(fdt_path_offset(dst, "/reserved-memory/framebuffer@fc800000") >= 0);
    assert(fdt_path_offset(dst, "/memory@81960000") >= 0);
    assert(fdt_path_offset(dst, "/memory@880000000") >= 0);
    assert(fdt_path_offset(dst, "/ddr-regions") >= 0);
    uint64_t address, size;
    assert(fdt_get_mem_rsv(dst, 0, &address, &size) == 0 && address == 0x81cf6000 && size == 0x1000);
}

static void test_absent_and_malformed(void)
{
    char line[LFDT_ABL_ARGS_MAX + 1];
    memset(line, 'a', sizeof(line));
    line[sizeof(line) - 1] = '\0';
    empty();
    assert(linux_fdt_transplant(abl, dst) == 0);
    assert(fdt_subnode_offset(dst, 0, "chosen") < 0);
    int c = fdt_add_subnode(abl, 0, "chosen");
    assert(fdt_setprop(abl, c, "bootargs", line + 1, sizeof(line) - 1) == 0);
    assert(linux_fdt_transplant(abl, dst) == 0);
    check("/chosen", key, line + 1, sizeof(line) - 1);
    assert(fdt_delprop(abl, c, "bootargs") == 0);
    assert(linux_fdt_transplant(abl, dst) == 0);
    check("/chosen", key, NULL, 0);
    const struct { const char *data; int size; } bad[] = {
        {line, sizeof(line)}, {"", 0}, {"", 1}, {"x", 1}, {"a\0b", 4}, {"a\nb", 4}, {"\xff", 2}
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        assert(fdt_setprop(abl, c, "bootargs", bad[i].data, bad[i].size) == 0);
        assert(linux_fdt_transplant(abl, dst) < 0);
        check("/chosen", key, NULL, 0);
    }
    assert(fdt_setprop(abl, c, "bootargs", "foo", 4) == 0);
    assert(linux_fdt_transplant(abl, dst) == 0);
    assert(lfdt_copy_bootargs(NULL, dst) == 0);
    check("/chosen", key, NULL, 0);
    assert(fdt_pack(dst) == 0);
    assert(linux_fdt_transplant(abl, dst) < 0); /* no slack, no silent truncation */
}

int main(void)
{
    test_piano_handoff();
    test_absent_and_malformed();
    return 0;
}
