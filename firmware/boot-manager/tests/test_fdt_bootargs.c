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

static void test_bounds(void)
{
    const char *names[] = {"linux,initrd-start", "linux,initrd-end"};
    const uint8_t be[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    struct lfdt_span ram;
    empty();
    assert(!lfdt_initrd(abl, &ram));
    int c = fdt_add_subnode(abl, 0, "chosen");
    assert(!lfdt_initrd(abl, &ram));
    for (unsigned i = 0; i < 2; ++i) {
        assert(!fdt_setprop(abl, c, names[i], be, 4));
        assert(!lfdt_initrd(abl, &ram));
        assert(!fdt_delprop(abl, c, names[i]));
    }
    for (int a = 0; a <= 9; ++a) {
        for (int b = 0; b <= 9; ++b) {
            assert(!fdt_setprop(abl, c, names[0], be, a));
            assert(!fdt_setprop(abl, c, names[1], be + (b <= 8), b));
            int good = a == b && (a == 4 || a == 8);
            assert(lfdt_initrd(abl, &ram) == good);
            if (good) {
                assert(ram.start == (a == 4 ? 0x01020304 : 0x0102030405060708ULL));
                assert(ram.end == (a == 4 ? 0x02030405 : 0x0203040506070809ULL));
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        assert(!fdt_setprop(abl, c, names[i], be, 4));
    }
    assert(!fdt_setprop(abl, c, "other", be, 4));
    assert(lfdt_initrd(abl, &ram));
    int off = fdt_first_property_offset(abl, c), n;
    struct lfdt_prop *alias = (struct lfdt_prop *)lfdt_get_prop_by_off(abl, off, &n);
    uint32_t saved = alias->nameoff;
    for (int i = 0; i < 2; ++i) {
        off = fdt_next_property_offset(abl, off);
        alias->nameoff = lfdt_get_prop_by_off(abl, off, &n)->nameoff;
        assert(!lfdt_initrd(abl, &ram));
    }
    alias->nameoff = UINT32_MAX;
    assert(!lfdt_initrd(abl, &ram));
    alias->nameoff = saved;
    int other = fdt_add_subnode(abl, 0, "chosen@0");
    assert(other >= 0 && !lfdt_initrd(abl, &ram));
    assert(!fdt_del_node(abl, other));
    /* Shortening chosenX preserves the padded name size. */
    other = fdt_add_subnode(abl, 0, "chosenX");
    assert(other >= 0);
    char *name = (char *)fdt_get_name(abl, other, &n);
    assert(name && n == 7);
    name[6] = 0;
    assert(!fdt_check_full(abl, sizeof(abl)));
    assert(!lfdt_initrd(abl, &ram));
    abl[0] ^= 1;
    assert(!lfdt_initrd(abl, &ram));
}

static void test_spans(void)
{
    struct lfdt_span ram = {8192, 8213}, fdt = {4096, 8192};
    assert(lfdt_initrd_safe(ram, 4096, 8213, 4096, fdt));
    assert(!lfdt_initrd_safe(ram, 4096, 8212, 4096, fdt));
    assert(!lfdt_initrd_safe(ram, 8193, 9000, 1, fdt));
    assert(!lfdt_initrd_safe(ram, 4096, 9000, 4097, fdt));
    assert(!lfdt_initrd_safe(ram, 4096, 9000, 0, fdt));
    assert(!lfdt_initrd_safe(ram, 4096, 9000, UINT64_MAX, fdt));
    const struct lfdt_span invalid[] = {{0,0}, {8192,8192}, {8192,8191}, {8192,8212}, {8193,8300}};
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i)
        assert(!lfdt_initrd_safe(invalid[i], 0, 9000, 1, fdt));
    const struct lfdt_span overlap[] = {{0,8193}, {8200,8201}, {8212,9000}, {9000,1}, {0,0}};
    for (unsigned i = 0; i < sizeof(overlap)/sizeof(*overlap); ++i)
        assert(!lfdt_initrd_safe(ram, 0, 9000, 1, overlap[i]));
    fdt = (struct lfdt_span){8213,9000};
    assert(lfdt_initrd_safe(ram, 0, 9000, 1, fdt));

    struct entry { lfdt_desc d; uint64_t extra; } map[] = {
        {{4,0,4096,0,2,8},0}, {{0,0,12288,12288,1,8},0}
    };
    ram.end = 12289;
    assert(lfdt_mapped(ram, map, sizeof(map), sizeof(*map)));
    assert(!lfdt_mapped(ram, NULL, sizeof(map), sizeof(*map)));
    assert(!lfdt_mapped(ram, map, sizeof(map), 0));
    assert(!lfdt_mapped(ram, map, sizeof(map), 8));
    assert(!lfdt_mapped(ram, map, sizeof(map)-1, sizeof(*map)));
    assert(!lfdt_mapped(ram, map, sizeof(*map), sizeof(*map)));
    assert(!lfdt_mapped(ram, map+1, sizeof(*map), sizeof(*map)));
    lfdt_desc one = {4,0,4096,0,3,8};
    assert(!lfdt_mapped(ram, &one, sizeof(one)-1, sizeof(one)-1));
    one.PhysicalStart++;
    assert(!lfdt_mapped(ram, &one, sizeof(one), sizeof(one)));
    lfdt_desc bad[] = {
        {4,0,16384,0,1,8}, {4,0,8192,0,2,8}, {4,0,12289,0,1,8},
        {7,0,12288,0,1,8}, {11,0,12288,0,1,8}, {4,0,12288,4096,1,8},
        {4,0,12288,0,1,0}, {4,0,12288,0,1,0x2008}, {4,0,12288,0,1,(1ULL<<63)|8},
        {4,0,12288,0,0,8}, {4,0,12288,0,UINT64_MAX,8}, {4,0,12288,0,UINT64_MAX>>12,8}
    };
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        map[1].d = bad[i];
        assert(!lfdt_mapped(ram, map, sizeof(map), sizeof(*map)));
    }
}

#define ASSIGN "androidboot.serialno="
#define GOOD ASSIGN "Ab_-"
static uint8_t tail[33000];

static void le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[i] = v >> (8*i);
}

static unsigned pack(const char *text, unsigned n)
{
    uint32_t sum = 0;
    memcpy(tail, text, n);
    for (unsigned i = 0; i < n; ++i) sum += tail[i];
    le32(tail+n, n);
    le32(tail+n+4, sum);
    memcpy(tail+n+8, "#BOOTCONFIG\n", 12);
    return n + 20;
}

static unsigned parse(unsigned len)
{
    const char *v = NULL;
    unsigned n = lfdt_bootconfig(tail, len, (struct lfdt_span){4096,4096+len}, &v);
    if (n) assert(n == 4 && !memcmp(v, "Ab_-", 4));
    else assert(!v);
    return n;
}

static void test_footer(void)
{
    static char text[32767] = GOOD;
    unsigned n = strlen(text);
    for (unsigned pad = 0; pad <= 5; ++pad)
        assert(parse(pack(text, n+pad)) == (pad <= 4 ? 4u : 0u));
    assert(!parse(pack(GOOD "\0x", n+2)));
    assert(!parse(pack(GOOD "\n#\0x", n+4)));
    unsigned len = pack(text, n);
    const char *v;
    assert(!lfdt_bootconfig(tail, len, (struct lfdt_span){1,len}, &v));
    assert(!lfdt_bootconfig(tail, len, (struct lfdt_span){len,1}, &v));
    assert(!lfdt_bootconfig(tail+1, len-1, (struct lfdt_span){0,len}, &v));
    for (unsigned i = 0; i < len; ++i) assert(!parse(i));
    for (unsigned i = 1; i <= 3; ++i) {
        tail[len+i-1] = 0;
        assert(!parse(len+i));
        tail[len+i-1] = 'x';
        assert(!parse(len+i));
        tail[len+i-1] = 0;
    }
    for (unsigned i = n; i < len; ++i) {
        tail[i] ^= 1;
        assert(!parse(len));
        tail[i] ^= 1;
    }
    le32(tail+n, UINT32_MAX);
    assert(!parse(len));
    le32(tail+n, n<<24);
    assert(!parse(len));
    le32(tail+n, n+1);
    assert(!parse(len));
    assert(!parse(pack(text, 0)));
    memset(text+n, ' ', sizeof(text)-n);
    assert(parse(pack(text, 32766)));
    assert(!parse(pack(text, 32767)));
}

static void test_records(void)
{
    const char *valid[] = {
        GOOD, GOOD "\n", "androidboot.serialno = Ab_-", " androidboot.serialno\t=\t\"Ab_-\" # hi\r\n",
        "\t\r\n # " GOOD "\nother = \"# " GOOD "\"\n" GOOD "# tail",
        "prefix." GOOD "\nandroidboot.serialno2=other\n" GOOD "\nother=42"
    };
    for (unsigned i = 0; i < sizeof(valid)/sizeof(*valid); ++i)
        assert(parse(pack(valid[i], strlen(valid[i]))));
    const char *invalid[] = {
        "", "# " GOOD, "x" GOOD, "other=\"" GOOD "\"", "Androidboot.serialno=Ab_-",
        "androidboot.serialno.extra=Ab_-", ASSIGN, ASSIGN "abc", ASSIGN "\"ab c\"",
        ASSIGN "a bc", ASSIGN "abc$", ASSIGN "abc|", ASSIGN "abc`", ASSIGN "abc\\",
        ASSIGN "abc\x80", ASSIGN "abc\x7f", ASSIGN "abc.", ASSIGN "'abcd'",
        ASSIGN "\"abcd", GOOD "\"", ASSIGN "\"abcd\"x", GOOD "\n" GOOD, GOOD "\n" ASSIGN "other",
        GOOD "\n" ASSIGN, GOOD "\r", GOOD "\n#\x01", GOOD "\nx=\xff", GOOD "\nx=abc\\\n",
        GOOD "\nandroidboot { serialno=xxxx }", GOOD "\nx=1; " GOOD, GOOD "\nx=1;", GOOD "\nx=1,2",
        GOOD "\nx+=abc", GOOD "\nx:=abc", GOOD "\nx={", GOOD "\nx=}", GOOD "\nx",
        GOOD "\nx=\"abc", GOOD "\nx=1 " GOOD, GOOD "\nx..y=1", GOOD "\nx=1=2"
    };
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i)
        assert(!parse(pack(invalid[i], strlen(invalid[i]))));
    char line[sizeof(ASSIGN)+65] = ASSIGN;
    const char *v;
    memset(line+strlen(ASSIGN), '9', 65);
    for (unsigned n = 3; n <= 65; ++n) {
        unsigned len = pack(line, strlen(ASSIGN)+n);
        assert(lfdt_bootconfig(tail, len, (struct lfdt_span){0,len}, &v) == (n >= 4 && n <= 64 ? n : 0));
    }
}

static void test_append(void)
{
    static const char cfg[] = "androidboot.flash.locked=0\n" GOOD;
    static const char flag[] = "hwid.project=9 bootconfig";
    static const char *skip[] = {
        "", "x", "mybootconfig", "bootconfig=1", "bootconfigs", "bootconfig " ASSIGN,
        GOOD "\tbootconfig", "bootconfig " ASSIGN "?", "bootconfig " ASSIGN "\"bad value\""
    };
    unsigned len = pack(cfg, strlen(cfg));
    struct lfdt_span ram = {4096,4096+len};
    assert(lfdt_needs_serial("\tbootconfig\tx" GOOD, sizeof("\tbootconfig\tx" GOOD)));
    assert(!lfdt_needs_serial(NULL, 0));
    assert(!lfdt_needs_serial("bootconfig", 10));
    assert(!lfdt_needs_serial("bootconfig\0x", 13));
    empty();
    int a = fdt_add_subnode(abl, 0, "chosen"), c = fdt_add_subnode(dst, 0, "chosen");
    assert(!fdt_setprop(abl, a, "bootargs", flag, sizeof(flag)));
    assert(!fdt_setprop(dst, c, "bootargs", "linux", 6));
    assert(!fdt_setprop(dst, c, "linux,initrd-start", "test", 4));
    assert(!fdt_setprop(dst, c, "linux,initrd-end", "more", 4));
    assert(!linux_fdt_transplant(abl, dst));
    uint8_t before[sizeof(abl)];
    memcpy(before, abl, sizeof(abl));
    assert(!lfdt_append_serial(dst, c, flag, sizeof(flag), tail, len-1, ram));
    check("/chosen", key, flag, sizeof(flag));
    assert(!lfdt_append_serial(dst, c, flag, sizeof(flag), tail, len, ram));
    const char result[] = "hwid.project=9 bootconfig " GOOD;
    check("/chosen", key, result, sizeof(result));
    check("/chosen", "bootargs", "linux", 6);
    check("/chosen", "linux,initrd-start", "test", 4);
    check("/chosen", "linux,initrd-end", "more", 4);
    assert(!memcmp(before, abl, sizeof(abl)));
    for (unsigned i = 0; i < sizeof(skip)/sizeof(*skip); ++i) {
        unsigned size = strlen(skip[i])+1;
        assert(!lfdt_needs_serial(skip[i], size));
        assert(!fdt_setprop(dst, c, key, skip[i], size));
        assert(!lfdt_append_serial(dst, c, skip[i], size, tail, len, ram));
        check("/chosen", key, skip[i], size);
    }
    char line[4097] = "bootconfig ";
    for (int cap = 4096; cap <= 4097; ++cap) {
        int size = cap - strlen(" " GOOD);
        memset(line+11, 'x', size-12);
        line[size-1] = 0;
        assert(!fdt_setprop(dst, c, key, line, size));
        const char *p = fdt_getprop(dst, c, key, NULL);
        assert(!lfdt_append_serial(dst, c, p, size, tail, len, ram));
        if (cap == 4096) strcpy(line+size-1, " " GOOD);
        check("/chosen", key, line, cap == 4096 ? cap : size);
    }
    assert(!fdt_setprop(dst, c, key, flag, sizeof(flag)));
    assert(!fdt_pack(dst));
    assert(lfdt_append_serial(dst, c, flag, sizeof(flag), tail, len, ram) < 0);
    check("/chosen", key, flag, sizeof(flag));
}

int main(void)
{
    test_bounds();
    test_spans();
    test_footer();
    test_records();
    test_append();
    test_piano_handoff();
    test_absent_and_malformed();
    return 0;
}
