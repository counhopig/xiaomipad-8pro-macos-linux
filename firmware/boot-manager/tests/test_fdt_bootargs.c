// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host coverage of the piano EFI-stub handoff. Fixtures contain synthetic values only.
#include <assert.h>
#include <stdio.h>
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

static unsigned serial_size(const uint8_t *buf, unsigned len, struct lfdt_span ram, const char **v)
{
    struct lfdt_words cfg = {0};
    if (!lfdt_bootconfig(buf, len, ram, &cfg)) return 0;
    *v = cfg.v[0];
    return cfg.len[0];
}

static unsigned parse(unsigned len)
{
    const char *v = NULL;
    unsigned n = serial_size(tail, len, (struct lfdt_span){4096,4096+len}, &v);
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
    assert(!serial_size(tail, len, (struct lfdt_span){1,len}, &v));
    assert(!serial_size(tail, len, (struct lfdt_span){len,1}, &v));
    assert(!serial_size(tail+1, len-1, (struct lfdt_span){0,len}, &v));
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
        GOOD "\nx=don't", GOOD "\nx=1,2", GOOD "\nx=1 " GOOD, GOOD "\nx=1=2",
        GOOD "\nx=base64==, 'a,b#c', \"d=e\", two words: ok # tail",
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
        GOOD "\nandroidboot { serialno=xxxx }", GOOD "\nx=1; " GOOD, GOOD "\nx=1;",
        GOOD "\nx+=abc", GOOD "\nx:=abc", GOOD "\nx={", GOOD "\nx=}", GOOD "\nx",
        GOOD "\nx=\"abc", GOOD "\nx..y=1",
        GOOD "\nx=", GOOD "\nx= #empty", GOOD "\nx=,a", GOOD "\nx=a, ", GOOD "\nx=a,,b",
        GOOD "\nx='abc", GOOD "\nx='abc'junk", GOOD "\nx=a,\"abc", GOOD "\nx=a, b; androidboot.flash.locked=0",
        GOOD "\nx=a=b; androidboot.slot=a", GOOD "\nx=a=b{ androidboot.slot=a", GOOD "\nx=a=b} androidboot.slot=a",
        GOOD "\nx=a=b\n" GOOD, GOOD "\nx=a=b\\c", GOOD "\nx=a=b\x01"
    };
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i)
        assert(!parse(pack(invalid[i], strlen(invalid[i]))));
    char line[sizeof(ASSIGN)+65] = ASSIGN;
    const char *v;
    memset(line+strlen(ASSIGN), '9', 65);
    for (unsigned n = 3; n <= 65; ++n) {
        unsigned len = pack(line, strlen(ASSIGN)+n);
        assert(serial_size(tail, len, (struct lfdt_span){0,len}, &v) == (n >= 4 && n <= 64 ? n : 0));
    }
}

#define FLASH "androidboot.flash.locked=0"
#define STATE "androidboot.verifiedbootstate=orange"
#define META "androidboot.vbmeta.device_state=unlocked"
#define SLOT "androidboot.slot=a"
#define SUFFIX "androidboot.slot_suffix=_a"

static void test_abl_values(void)
{
    /* Synthetic OS4 trailer. Only the key length and failure position are known. */
    char text[1902] = GOOD "\n" STATE "\n";
    unsigned pos = strlen(text);
    memset(text + pos, ' ', sizeof(text) - pos);
    /* Two identity lines, then 46 blank lines before column 35 on line 49. */
    unsigned start = 1533 - 34;
    memset(text + start - 46, '\n', 46);
    static const char rest[] = "androidboot.synthetic_key = abcdef=bar\n"
                               "androidboot.payload = base64==\n" FLASH "\n" META "\n" SLOT "\n" SUFFIX "\n";
    memcpy(text + start, rest, sizeof(rest) - 1);
    assert(text[1533] == '=');
    unsigned len = pack(text, sizeof(text));
    struct lfdt_words cfg = {0};
    assert(lfdt_bootconfig(tail, len, (struct lfdt_span){0,len}, &cfg));
    const char *values[] = {"Ab_-", "0", "orange", "unlocked", "a", "_a"};
    for (unsigned i = 0; i < LFDT_KEYS; ++i)
        assert(cfg.v[i] && lfdt_exact(cfg.v[i], cfg.len[i], values[i]));

    const char *bad[] = {GOOD "=x", FLASH "=x", STATE "=x", META "=x", SLOT "=x", SUFFIX "=x",
                         ASSIGN "abcd,efgh", "androidboot.slot=a,a",
                         GOOD ",x", FLASH ",x", STATE ",x", META ",x", SLOT ",x", SUFFIX ",x"};
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        struct lfdt_words words = {0};
        assert(!lfdt_records(bad[i], strlen(bad[i]), &words));
    }
}

static void test_append(void)
{
    static const char cfg[] = "androidboot.flash.locked=0\n" GOOD;
    static const char flag[] = "hwid.project=9 bootconfig";
    static const char *skip[] = {
        "", "x", "mybootconfig", "bootconfig=1", "bootconfigs"
    };
    unsigned len = pack(cfg, strlen(cfg));
    struct lfdt_span ram = {4096,4096+len};
    assert(lfdt_cmdline("\tbootconfig\tx" GOOD, sizeof("\tbootconfig\tx" GOOD), NULL));
    assert(!lfdt_cmdline(NULL, 0, NULL));
    assert(!lfdt_cmdline("bootconfig", 10, NULL));
    assert(!lfdt_cmdline("bootconfig\0x", 13, NULL));
    empty();
    int a = fdt_add_subnode(abl, 0, "chosen"), c = fdt_add_subnode(dst, 0, "chosen");
    assert(!fdt_setprop(abl, a, "bootargs", flag, sizeof(flag)));
    assert(!fdt_setprop(dst, c, "bootargs", "linux", 6));
    assert(!fdt_setprop(dst, c, "linux,initrd-start", "test", 4));
    assert(!fdt_setprop(dst, c, "linux,initrd-end", "more", 4));
    assert(!linux_fdt_transplant(abl, dst));
    uint8_t before[sizeof(abl)];
    memcpy(before, abl, sizeof(abl));
    assert(lfdt_merge_bootconfig(dst, c, flag, sizeof(flag), tail, len-1, ram) < 0);
    check("/chosen", key, flag, sizeof(flag));
    assert(!lfdt_merge_bootconfig(dst, c, flag, sizeof(flag), tail, len, ram));
    const char result[] = "hwid.project=9 bootconfig " GOOD " " FLASH;
    check("/chosen", key, result, sizeof(result));
    check("/chosen", "bootargs", "linux", 6);
    check("/chosen", "linux,initrd-start", "test", 4);
    check("/chosen", "linux,initrd-end", "more", 4);
    assert(!memcmp(before, abl, sizeof(abl)));
    for (unsigned i = 0; i < sizeof(skip)/sizeof(*skip); ++i) {
        unsigned size = strlen(skip[i])+1;
        assert(!lfdt_cmdline(skip[i], size, NULL));
        assert(!fdt_setprop(dst, c, key, skip[i], size));
        check("/chosen", key, skip[i], size);
    }
    char line[4097] = "bootconfig ";
    for (int cap = 4096; cap <= 4097; ++cap) {
        int size = cap - strlen(" " GOOD " " FLASH);
        memset(line+11, 'x', size-12);
        line[size-1] = 0;
        assert(!fdt_setprop(dst, c, key, line, size));
        const char *p = fdt_getprop(dst, c, key, NULL);
        assert(lfdt_merge_bootconfig(dst, c, p, size, tail, len, ram) == (cap == 4096 ? 0 : -1));
        if (cap == 4096) strcpy(line+size-1, " " GOOD " " FLASH);
        check("/chosen", key, line, cap == 4096 ? cap : size);
    }
    assert(!fdt_setprop(dst, c, key, flag, sizeof(flag)));
    assert(!fdt_pack(dst));
    assert(lfdt_merge_bootconfig(dst, c, flag, sizeof(flag), tail, len, ram) < 0);
    check("/chosen", key, flag, sizeof(flag));
}

// Compile the actual transplant path with synthetic EFI services and RAM.
#include <stdlib.h>
#include "../BootHandoff.h"
#define PIANO_BRIDGE_HOST_TEST
#define EFI_MEMORY_DESCRIPTOR_VERSION 1
#define STATIC static
#define CONST const
#define VOID void
#define TRUE 1
#define FALSE 0
#define MIN(a,b) ((a)<(b)?(a):(b))
typedef uint8_t UINT8, BOOLEAN;
typedef uint32_t UINT32;
typedef int32_t INT32;
typedef uint64_t UINT64;
typedef uintptr_t UINTN;
typedef char CHAR8;
typedef int EFI_STATUS;
typedef lfdt_desc EFI_MEMORY_DESCRIPTOR;
enum { EFI_SUCCESS, EFI_VOLUME_CORRUPTED, EFI_BUFFER_TOO_SMALL, UniXNUEntryLinux,
       EfiBootServicesData = 4, EfiReservedMemoryType = 0 };
typedef struct {
    const char *Id;
    int Type, Volume;
    const stage0_u16 *Path, *Initrd, *Dtb, *ArgsFile;
} UNIXNU_ENTRY;
typedef struct { uint32_t type, len; } EFI_HOB_GENERIC_HEADER;
typedef struct {
    EFI_HOB_GENERIC_HEADER h;
    UINT64 PhysicalStart, ResourceLength, ResourceType;
} EFI_HOB_RESOURCE_DESCRIPTOR;
typedef struct {
    EFI_HOB_GENERIC_HEADER h;
    struct { UINT64 MemoryBaseAddress, MemoryLength, MemoryType, Name; } AllocDescriptor;
} EFI_HOB_MEMORY_ALLOCATION;
enum { EFI_HOB_TYPE_RESOURCE_DESCRIPTOR = 1, EFI_HOB_TYPE_MEMORY_ALLOCATION, EFI_RESOURCE_SYSTEM_MEMORY };
#define GET_HOB_TYPE(p) (((EFI_HOB_GENERIC_HEADER *)(p))->type)
#define GET_HOB_LENGTH(p) (((EFI_HOB_GENERIC_HEADER *)(p))->len)
#define END_OF_HOB_LIST(p) (!GET_HOB_TYPE(p))
#define GET_NEXT_HOB(p) ((uint8_t *)(p) + GET_HOB_LENGTH(p))
#define IsZeroGuid(p) (*(p) == 0)
static struct {
    EFI_HOB_RESOURCE_DESCRIPTOR r;
    EFI_HOB_MEMORY_ALLOCATION a[2];
    EFI_HOB_GENERIC_HEADER end;
} hobs;
#define GetHobList() (&hobs.r)
#define FdtGetProp fdt_getprop
#define FdtTotalSize(p) (sizeof(abl))
#define MenuCheckpoint(msg) ((void)0)
#define HANDOFF_HAS(p,field) ((p) != NULL)
struct handoff { const void *fdt; unsigned size; };
enum { HANDOFF_OFFSET = 80 };
static _Alignas(4096) struct {
    uint8_t header[64], padding[HANDOFF_OFFSET - 64];
    struct handoff handoff;
    uint8_t rest[12 * 4096 - HANDOFF_OFFSET - sizeof(struct handoff)];
} memory;
#define PIANO_KERNEL_LOAD ((UINTN)&memory)
#define PIANO_INITRD_TOP (PIANO_KERNEL_LOAD + sizeof(memory))
static struct handoff *record;
#define GetEntryHandoff() record
static int mHaveAndroid, mHandoffSeen, mInstalledOs;
static int reads, calls, pools, fail_alloc, retries, map_version = 1;
static size_t probe_size = sizeof(lfdt_desc)*2;
static struct { lfdt_desc d; uint64_t extra; } descriptors[2];

static void *AllocatePool(size_t n)
{
    if (fail_alloc == pools + 1) return NULL;
    ++pools;
    return malloc(n);
}

static void FreePool(void *p)
{
    assert(p && pools > 0);
    --pools;
    free(p);
}

static int map_memory(UINTN *bytes, lfdt_desc *map, UINTN *k, UINTN *stride, UINT32 *version)
{
    ++calls;
    *version = map_version;
    *k = 1;
    *stride = sizeof(*descriptors);
    if (map && calls > retries + 1) {
        assert(*bytes >= sizeof(descriptors));
        memcpy(map, descriptors, sizeof(descriptors));
        *bytes = sizeof(descriptors);
        return EFI_SUCCESS;
    }
    *bytes = probe_size;
    return EFI_BUFFER_TOO_SMALL;
}

static struct services { int (*GetMemoryMap)(UINTN *, lfdt_desc *, UINTN *, UINTN *, UINT32 *); }
    services = {map_memory}, *gBS = &services;

static void CopyMem(void *dstp, const void *src, size_t n)
{
    if (!reads) assert(src == memory.header && n == 64);
    else assert(reads == 1 && n == 32789 && (UINTN)src == PIANO_INITRD_TOP - 17 - n);
    ++reads;
    memcpy(dstp, src, n);
}

#include "../PianoBootBridge.c"

#define FLAG "hwid.project=9 bootconfig"
#define PATH u"\\EFI\\installer\\fixture\\"
static UNIXNU_ENTRY installer = {"installer", UniXNUEntryLinux, 1, PATH u"Image",
                                 PATH u"initramfs.img", PATH u"piano.dtb", PATH u"cmdline"};

static int blocked, bad_range;
static void bridge_input(UNIXNU_ENTRY *entry, UINTN address, const char *args,
                         int maps, int copies, const char *expected)
{
    calls = reads = 0;
    empty();
    int a = fdt_add_subnode(abl, 0, "chosen"), c = fdt_add_subnode(dst, 0, "chosen");
    uint64_t start = __builtin_bswap64(address);
    uint64_t end = __builtin_bswap64(PIANO_INITRD_TOP - 17);
    assert(!fdt_setprop(abl, a, "bootargs", args, strlen(args)+1));
    if (bad_range == 1) start = 0;
    if (bad_range != 2) assert(!fdt_setprop(abl, a, "linux,initrd-start", &start, 8));
    assert(!fdt_setprop(abl, a, "linux,initrd-end", &end, 8));
    assert(!fdt_setprop(dst, c, "bootargs", "linux", 6));
    assert(!fdt_setprop(dst, c, "linux,initrd-start", "test", 4));
    assert(!fdt_setprop(dst, c, "linux,initrd-end", "more", 4));
    assert(!fdt_setprop(dst, c, key, "stale", 6));
    uint8_t before[sizeof(abl)];
    memcpy(before, abl, sizeof(abl));
    assert(PianoTransplantLinuxFdt(entry, dst) == (blocked ? EFI_VOLUME_CORRUPTED : EFI_SUCCESS));
    assert(!pools && calls == maps && reads == copies);
    check("/chosen", key, expected, expected ? strlen(expected)+1 : 0);
    check("/chosen", "bootargs", "linux", 6);
    check("/chosen", "linux,initrd-start", "test", 4);
    check("/chosen", "linux,initrd-end", "more", 4);
    assert(!memcmp(before, abl, sizeof(abl)));
}

static void bridge_case(const char *args, int maps, int copies, const char *expected)
{
    bridge_input(&installer, PIANO_KERNEL_LOAD + 8192, args, maps, copies, expected);
}

static void load_config(const char *text)
{
    unsigned n = pack(text, strlen(text));
    memcpy(memory.rest + sizeof(memory.rest) - 17 - n, tail, n);
}

static void test_state(const char *fixture)
{
    const char *bad[] = {
        FLASH "\n" FLASH, STATE "\n" STATE, META "\n" META, SLOT "\n" SLOT, SUFFIX "\n" SUFFIX,
        GOOD "\n" GOOD, FLASH "\nandroidboot.flash.locked=1", "androidboot.flash.locked=1",
        "androidboot.verifiedbootstate=green", "androidboot.verifiedbootstate=yellow",
        "androidboot.verifiedbootstate=red", "androidboot.vbmeta.device_state=locked",
        "androidboot.slot=b", "androidboot.slot_suffix=_b", SLOT "\nandroidboot.slot_suffix=_b",
        "androidboot.slot_suffix=_aX", "androidboot.flash.locked=00", "androidboot.slot=\"\"",
        "androidboot.verifiedbootstate=\"orange \"", "androidboot.slot:=a", "x { y=1 }"
    };
    load_config(ASSIGN "DEMO0001\n" FLASH "\nandroidboot.verifiedbootstate = \"orange\"\n"
                META "\n" SUFFIX "\nhwid.project=9\nandroidboot.extra=foo=bar");
#define RECOVERED " " ASSIGN "DEMO0001 " FLASH " " STATE " " META " " SUFFIX
    bridge_case(FLAG, 2, 2, FLAG RECOVERED);
    if (fixture) {
        FILE *out = fopen(fixture, "w");
        assert(out && fputs(fdt_getprop(dst, fdt_path_offset(dst, "/chosen"), key, NULL), out) >= 0);
        assert(!fclose(out));
    }
    bridge_case("bootconfig", 2, 2, "bootconfig" RECOVERED);
#define READY FLAG " " GOOD " " FLASH
    blocked = 1;
    const char *overlap[] = {READY, FLAG " " STATE, FLAG " " META, FLAG " " SUFFIX};
    for (unsigned i = 0; i < sizeof(overlap)/sizeof(*overlap); ++i)
        bridge_case(overlap[i], 2, 2, overlap[i]);
    blocked = 0;
    bridge_case(FLAG " " GOOD, 2, 2, READY " " STATE " " META " " SUFFIX);
    load_config("androidboot.slot=_a");
    bridge_case(READY, 2, 2, READY " androidboot.slot=_a");
    load_config("androidboot.extra=ignored");
    bridge_case(READY, 2, 2, READY);
    load_config(SUFFIX);
#define QUOTED FLAG " androidboot.flash.locked=\"0\""
    bridge_case(QUOTED, 2, 2, QUOTED " " SUFFIX);
    bridge_case(READY " " SLOT, 2, 2, READY " " SLOT " " SUFFIX);
    load_config(STATE);
    bridge_case(FLAG, 2, 2, FLAG " " STATE);
    load_config(GOOD);
    bridge_case(FLAG, 2, 2, FLAG " " GOOD);
    load_config(SLOT "\n" SUFFIX);
    bridge_case(FLAG " " STATE, 2, 2, FLAG " " STATE " " SLOT " " SUFFIX);
    bridge_case(READY, 2, 2, READY " " SLOT " " SUFFIX);
    load_config("androidboot.slot_suffix=_b");
    blocked = 1;
    bridge_case(READY " " SLOT, 2, 2, READY " " SLOT);
    load_config(META);
    bridge_case(FLAG, 2, 2, FLAG);
    load_config(SLOT "\n" SUFFIX);
    bridge_case(READY " " SLOT, 2, 2, READY " " SLOT);
    for (bad_range = 2; bad_range; --bad_range) bridge_case(READY, 0, 0, READY);
    bridge_case(FLAG, 2, 2, FLAG);
    load_config(STATE "\n" SLOT);
    const char *invalid[] = {READY " " FLASH, READY " androidboot.slot_suffix=_b",
        READY " androidboot.verifiedbootstate=green", READY " androidboot.vbmeta.device_state=locked",
        FLAG " androidboot.flash.locked=1", FLAG " " ASSIGN, FLAG " " ASSIGN "?", READY " " GOOD};
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i)
        bridge_case(invalid[i], 2, 2, invalid[i]);
    for (unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        load_config(bad[i]);
        bridge_case(READY, 2, 2, READY);
        char mixed[256];
        snprintf(mixed, sizeof(mixed), GOOD "\n" FLASH "\n%s", bad[i]);
        load_config(mixed);
        bridge_case(FLAG, 2, 2, FLAG);
    }
    blocked = 0;
}

static void test_bridge(const char *fixture)
{
    UINTN base = PIANO_KERNEL_LOAD;
    hobs.r = (EFI_HOB_RESOURCE_DESCRIPTOR){{1,sizeof(hobs.r)},base,sizeof(memory),3};
    for (unsigned i = 0; i < 2; ++i) {
        UINTN address = base + 6*4096*i;
        hobs.a[i] = (EFI_HOB_MEMORY_ALLOCATION){{2,sizeof(hobs.a[i])},{address,6*4096,4*i,0}};
        descriptors[i].d = (lfdt_desc){4*i,0,address,0,6,8};
    }
    record = &memory.handoff;
    *record = (struct handoff){abl,sizeof(*record)};
    mHandoffSeen = mHaveAndroid = 1;
    le32(memory.header+16, 8192);
    le32(memory.header+56, 0x644d5241);
    test_state(fixture);
    const char cfg[] = "androidboot.flash.locked=0\n" GOOD;
    unsigned len = pack(cfg, strlen(cfg));
    uint8_t *payload = memory.rest + sizeof(memory.rest) - 17 - len;
    memcpy(payload, tail, len);
    bridge_case(FLAG, 2, 2, FLAG " " GOOD " " FLASH);
    blocked = 1;
    *payload ^= 1;
    bridge_case(FLAG, 2, 2, FLAG);
    *payload ^= 1;
    map_version = 0;
    bridge_case(FLAG, 2, 0, FLAG);
    map_version = 1;
    probe_size = SIZE_MAX;
    bridge_case(FLAG, 1, 0, FLAG);
    probe_size = 0;
    bridge_case(FLAG, 1, 0, FLAG);
    probe_size = sizeof(descriptors);
    retries = 1;
    blocked = 0;
    bridge_case(FLAG, 3, 2, FLAG " " GOOD " " FLASH);
    blocked = 1;
    retries = 2;
    bridge_case(FLAG, 3, 0, FLAG);
    retries = 0;
    for (fail_alloc = 2; fail_alloc; --fail_alloc) bridge_case(FLAG, fail_alloc-1, 0, FLAG);

    memory.header[56] ^= 1;
    bridge_case(FLAG, 2, 1, FLAG);
    memory.header[56] ^= 1;
    const unsigned sizes[] = {0,64,HANDOFF_OFFSET,8193};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(*sizes); ++i) {
        le32(memory.header+16, sizes[i]);
        bridge_case(FLAG, 2, 1, FLAG);
    }
    le32(memory.header+16, 8192);
    le32(memory.header+20, 1);
    bridge_case(FLAG, 2, 1, FLAG);
    le32(memory.header+20, 0);
    bridge_input(&installer, base + 8193, FLAG, 0, 0, FLAG);

    // Exclude just the header, then just the end of the tail.
    EFI_HOB_RESOURCE_DESCRIPTOR resource = hobs.r;
    hobs.r.PhysicalStart += 4096;
    hobs.r.ResourceLength -= 4096;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.r.PhysicalStart = base;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.r = resource;

    EFI_HOB_MEMORY_ALLOCATION first = hobs.a[0], last = hobs.a[1];
    hobs.a[0].AllocDescriptor.MemoryBaseAddress += 4096;
    hobs.a[0].AllocDescriptor.MemoryLength -= 4096;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.a[0] = first;
    hobs.a[1].AllocDescriptor.MemoryLength -= 4096;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.a[1] = last;

    // An unrelated aligned allocation wraps to zero after full coverage.
    hobs.a[0].AllocDescriptor.MemoryLength = sizeof(memory);
    hobs.a[1].AllocDescriptor.MemoryBaseAddress = PIANO_INITRD_TOP;
    hobs.a[1].AllocDescriptor.MemoryLength = 0 - PIANO_INITRD_TOP;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.a[0] = first;
    hobs.a[1] = last;

    lfdt_desc head = descriptors[0].d;
    descriptors[0].d.PhysicalStart += 4096;
    descriptors[0].d.NumberOfPages--;
    bridge_case(FLAG, 2, 0, FLAG);
    descriptors[0].d.PhysicalStart = base; // Interior gap, same final end.
    bridge_case(FLAG, 2, 0, FLAG);
    descriptors[0].d = head;
    descriptors[0].d.NumberOfPages += 1ULL << 52;
    bridge_case(FLAG, 2, 0, FLAG);
    descriptors[0].d = head;

    for (unsigned i = 0; i < 2; ++i) {
        lfdt_desc saved = descriptors[i].d;
        descriptors[i].d.Type = 11;
        bridge_case(FLAG, 2, 0, FLAG);
        descriptors[i].d = saved;
        EFI_HOB_MEMORY_ALLOCATION original = hobs.a[i];
        hobs.a[i].AllocDescriptor.MemoryType = 7;
        bridge_case(FLAG, 0, 0, FLAG);
        hobs.a[i].AllocDescriptor.MemoryType = 4;
        hobs.a[i].AllocDescriptor.MemoryLength = UINT64_MAX;
        bridge_case(FLAG, 0, 0, FLAG);
        hobs.a[i] = original;
    }
    hobs.a[1].AllocDescriptor.MemoryBaseAddress += 4096;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.a[1].AllocDescriptor.MemoryBaseAddress -= 8192;
    hobs.a[1].AllocDescriptor.MemoryLength += 4096;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.a[1] = last;
    hobs.a[1].AllocDescriptor.Name = 1;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.a[1].AllocDescriptor.Name = 0;
    hobs.a[1].h.len = 8;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.a[1].h.len = sizeof(hobs.a[1]);
    hobs.r.h.len = 0;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.r.h.len = 8;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.r.h.len = sizeof(hobs.r);
    hobs.r.ResourceType = 0;
    bridge_case(FLAG, 0, 0, FLAG);
    hobs.r.ResourceType = EFI_RESOURCE_SYSTEM_MEMORY;
    blocked = 0;
    bridge_case("v2", 0, 0, "v2");
    bridge_input(NULL, base + 8192, FLAG, 0, 0, FLAG);
    installer.Type = 0;
    bridge_case(FLAG, 0, 0, FLAG);
    installer.Type = UniXNUEntryLinux;
    installer.Volume = 0;
    bridge_case(FLAG, 0, 0, FLAG);
    installer.Volume = 1;
    installer.Id = "linux";
    bridge_case(FLAG, 0, 0, FLAG);
    installer.Id = "installer";
    installer.Path = NULL;
    bridge_case(FLAG, 0, 0, FLAG);
    installer.Path = PATH u"Image";
    mHaveAndroid = 0;
    bridge_case(FLAG, 0, 0, FLAG);
    mHaveAndroid = 1;
    mHandoffSeen = 0;
    bridge_case(FLAG, 0, 0, FLAG);
    mHandoffSeen = 1;
    record = NULL;
    bridge_case(FLAG, 0, 0, NULL);
}

int main(int argc, char **argv)
{
    test_abl_values();
    test_bridge(argc == 2 ? argv[1] : NULL);
    test_bounds();
    test_spans();
    test_footer();
    test_records();
    test_append();
    test_piano_handoff();
    test_absent_and_malformed();
    return 0;
}
