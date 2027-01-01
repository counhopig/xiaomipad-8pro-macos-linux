/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Transplant ABL runtime nodes from the live Android FDT into Linux's DTB
 * using libfdt (EDK II FdtLib in UEFI, libfdt in host unit tests):
 *   - /hypervisor (Gunyah capability, watchdog IRQ and resource-manager RPC,
 *     read by Linux drivers/virt/gunyah/rsc_mgr.c), stripping phandle and
 *     linux,phandle so vendor phandles cannot collide with the Linux DTB;
 *   - /ddr-regions and /memory (read from /sys/firmware/fdt by
 *     tools/piano-memory.py), optional when absent in the source FDT;
 *   - /chosen/bootargs as a separate property for the installer. The EFI
 *     stub supplies Linux's command line, which must stay independent.
 */
#pragma once

#ifdef MDE_CPU_AARCH64
#include <Library/BaseLib.h>
#include <Library/FdtLib.h>
typedef INT32  lfdt_i32;
typedef UINT32 lfdt_u32;
#define lfdt_32_to_cpu(x)                        Fdt32ToCpu(x)
#define lfdt_check_header(fdt)                   FdtCheckHeader(fdt)
#define lfdt_subnode_offset(fdt, parent, name)   FdtSubnodeOffset((fdt), (parent), (name))
#define lfdt_first_subnode(fdt, node)            FdtFirstSubnode((fdt), (node))
#define lfdt_next_subnode(fdt, node)             FdtNextSubnode((fdt), (node))
#define lfdt_get_name(fdt, node, lenp)           FdtGetName((fdt), (node), (lenp))
#define lfdt_first_prop_off(fdt, node)           FdtFirstPropertyOffset((fdt), (node))
#define lfdt_next_prop_off(fdt, off)             FdtNextPropertyOffset((fdt), (off))
#define lfdt_get_prop_by_off(fdt, off, lenp)     ((const struct lfdt_prop *)FdtGetPropertyByOffset((fdt), (off), (lenp)))
#define lfdt_get_string(fdt, stroff)             FdtGetString((fdt), (stroff), NULL)
#define lfdt_add_subnode(fdt, parent, name)      FdtAddSubnode((fdt), (parent), (name))
#define lfdt_del_node(fdt, node)                 FdtDelNode((fdt), (node))
#define lfdt_delprop(fdt, node, name)            FdtDelProp((fdt), (node), (name))
#define lfdt_setprop(fdt, node, name, val, len)  FdtSetProp((fdt), (node), (name), (val), (UINT32)(len))
#define lfdt_streq(a, b)                         (AsciiStrCmp((a), (b)) == 0)
#else
#include <stdint.h>
#include <string.h>
typedef int32_t  lfdt_i32;
typedef uint32_t lfdt_u32;
extern int         fdt_check_header(const void *fdt);
extern int         fdt_subnode_offset(const void *fdt, int parentoffset, const char *name);
extern int         fdt_first_subnode(const void *fdt, int offset);
extern int         fdt_next_subnode(const void *fdt, int offset);
extern const char *fdt_get_name(const void *fdt, int nodeoffset, int *lenp);
extern int         fdt_first_property_offset(const void *fdt, int nodeoffset);
extern int         fdt_next_property_offset(const void *fdt, int offset);
extern const void *fdt_get_property_by_offset(const void *fdt, int offset, int *lenp);
extern const char *fdt_get_string(const void *fdt, int stroffset, int *lenp);
extern int         fdt_add_subnode(void *fdt, int parentoffset, const char *name);
extern int         fdt_del_node(void *fdt, int nodeoffset);
extern int         fdt_delprop(void *fdt, int nodeoffset, const char *name);
extern int         fdt_setprop(void *fdt, int nodeoffset, const char *name, const void *val, int len);
static inline lfdt_u32 lfdt_32_to_cpu(lfdt_u32 v) { return __builtin_bswap32(v); }
#define lfdt_check_header(fdt)                   fdt_check_header(fdt)
#define lfdt_subnode_offset(fdt, parent, name)   fdt_subnode_offset((fdt), (parent), (name))
#define lfdt_first_subnode(fdt, node)            fdt_first_subnode((fdt), (node))
#define lfdt_next_subnode(fdt, node)             fdt_next_subnode((fdt), (node))
#define lfdt_get_name(fdt, node, lenp)           fdt_get_name((fdt), (node), (lenp))
#define lfdt_first_prop_off(fdt, node)           fdt_first_property_offset((fdt), (node))
#define lfdt_next_prop_off(fdt, off)             fdt_next_property_offset((fdt), (off))
#define lfdt_get_prop_by_off(fdt, off, lenp)     ((const struct lfdt_prop *)fdt_get_property_by_offset((fdt), (off), (lenp)))
#define lfdt_get_string(fdt, stroff)             fdt_get_string((fdt), (stroff), NULL)
#define lfdt_add_subnode(fdt, parent, name)      fdt_add_subnode((fdt), (parent), (name))
#define lfdt_del_node(fdt, node)                 fdt_del_node((fdt), (node))
#define lfdt_delprop(fdt, node, name)            fdt_delprop((fdt), (node), (name))
#define lfdt_setprop(fdt, node, name, val, len)  fdt_setprop((fdt), (node), (name), (val), (len))
#define lfdt_streq(a, b)                         (strcmp((a), (b)) == 0)
#endif

struct lfdt_prop {
    lfdt_u32 tag;
    lfdt_u32 len;
    lfdt_u32 nameoff;
    char     data[];
};

static int lfdt_copy_subtree(const void *src, lfdt_i32 src_off, void *dst, lfdt_i32 dst_parent,
                             const char *name, unsigned depth)
{
    if (depth > 8u) return -1;
    lfdt_i32 dst_node = lfdt_add_subnode(dst, dst_parent, name);
    if (dst_node < 0) return dst_node;

    for (lfdt_i32 poff = lfdt_first_prop_off(src, src_off); poff >= 0; poff = lfdt_next_prop_off(src, poff)) {
        lfdt_i32 plen = 0;
        const struct lfdt_prop *prop = lfdt_get_prop_by_off(src, poff, &plen);
        if (!prop || plen < 0) return -1;
        const char *pname = lfdt_get_string(src, (lfdt_i32)lfdt_32_to_cpu(prop->nameoff));
        if (!pname) return -1;
        if (lfdt_streq(pname, "phandle") || lfdt_streq(pname, "linux,phandle")) continue;
        int rc = lfdt_setprop(dst, dst_node, pname, prop->data, plen);
        if (rc < 0) return rc;
    }
    for (lfdt_i32 child = lfdt_first_subnode(src, src_off); child >= 0; child = lfdt_next_subnode(src, child)) {
        lfdt_i32 nlen = 0;
        const char *cname = lfdt_get_name(src, child, &nlen);
        if (!cname || nlen <= 0) return -1;
        int rc = lfdt_copy_subtree(src, child, dst, dst_node, cname, depth + 1u);
        if (rc < 0) return rc;
    }
    return 0;
}

static inline int lfdt_node_matches(const char *name, const char *base)
{
    if (!name || !base) return 0;
    while (*base) {
        if (*name != *base) return 0;
        ++name;
        ++base;
    }
    return (*name == '\0' || *name == '@') ? 1 : 0;
}

/* Use the board's 4 KiB boot argument budget (DarwinBundle.h), including
 * the terminating NUL. Never truncate device identity or combine strings. */
#define LFDT_ABL_ARGS_MAX 4096

static inline int lfdt_copy_bootargs(const void *abl, void *linux_fdt)
{
    const char *key = "piano,abl-bootargs";
    lfdt_i32 dst = lfdt_subnode_offset(linux_fdt, 0, "chosen");
    const char *args = NULL;
    lfdt_i32 size = 0;
    lfdt_i32 src = abl ? lfdt_subnode_offset(abl, 0, "chosen") : -1;
    for (lfdt_i32 off = src < 0 ? -1 : lfdt_first_prop_off(abl, src); off >= 0;
         off = lfdt_next_prop_off(abl, off)) {
        lfdt_i32 len = 0;
        const struct lfdt_prop *p = lfdt_get_prop_by_off(abl, off, &len);
        if (!p || len < 0) return -1;
        const char *name = lfdt_get_string(abl, (lfdt_i32)lfdt_32_to_cpu(p->nameoff));
        if (!name) return -1;
        if (!lfdt_streq(name, "bootargs")) continue;
        if (args || len < 2 || len > LFDT_ABL_ARGS_MAX || p->data[len - 1] != '\0') return -1;
        for (lfdt_i32 i = 0; i < len - 1; ++i) {
            unsigned char c = (unsigned char)p->data[i];
            if (c != '\t' && (c < 0x20 || c > 0x7e)) return -1;
        }
        args = p->data;
        size = len;
    }
    if (!args) {
        /* No ABL identity on this boot. Discard stale data from the base DTB.
         * Both FdtLib and libfdt return -FDT_ERR_NOTFOUND (-1) if absent. */
        int rc = dst < 0 ? dst : lfdt_delprop(linux_fdt, dst, key);
        return rc == -1 ? 0 : rc;
    }
    if (dst < 0) dst = lfdt_add_subnode(linux_fdt, 0, "chosen");
    return dst < 0 ? dst : lfdt_setprop(linux_fdt, dst, key, args, size);
}

#ifdef MDE_CPU_AARCH64
typedef UINT64 lfdt_u64;
typedef EFI_MEMORY_DESCRIPTOR lfdt_desc;
#else
typedef uint64_t lfdt_u64;
typedef struct {
    lfdt_u32 Type, pad;
    lfdt_u64 PhysicalStart, VirtualStart, NumberOfPages, Attribute;
} lfdt_desc;
#endif

struct lfdt_span { lfdt_u64 start, end; };

static inline int lfdt_initrd(const void *abl, struct lfdt_span *out)
{
    lfdt_i32 node = -1, off, width = 0, n;
    lfdt_u64 addr[2] = {0, 0};
    unsigned seen = 0;
    if (!abl || lfdt_check_header(abl)) return 0;
    for (off = lfdt_first_subnode(abl, 0); off >= 0; off = lfdt_next_subnode(abl, off)) {
        const char *name = lfdt_get_name(abl, off, &n);
        if (!name || n <= 0) return 0;
        if (!lfdt_node_matches(name, "chosen")) continue;
        if (node >= 0 || !lfdt_streq(name, "chosen")) return 0;
        node = off;
    }
    if (off != -1 || node < 0) return 0;
    for (off = lfdt_first_prop_off(abl, node); off >= 0; off = lfdt_next_prop_off(abl, off)) {
        const struct lfdt_prop *p = lfdt_get_prop_by_off(abl, off, &n);
        if (!p || n < 0) return 0;
        const char *name = lfdt_get_string(abl, (lfdt_i32)lfdt_32_to_cpu(p->nameoff));
        if (!name) return 0;
        unsigned i = lfdt_streq(name, "linux,initrd-end");
        if (!i && !lfdt_streq(name, "linux,initrd-start")) continue;
        if ((seen & (1u << i)) || (n != 4 && n != 8) || (width && width != n)) return 0;
        seen |= 1u << i;
        width = n;
        for (int j = 0; j < n; ++j) addr[i] = (addr[i] << 8) | (unsigned char)p->data[j];
    }
    if (off != -1 || seen != 3) return 0;
    *out = (struct lfdt_span){addr[0], addr[1]};
    return 1;
}

static inline int lfdt_initrd_safe(struct lfdt_span ram, lfdt_u64 load, lfdt_u64 top,
                                   lfdt_u64 image_size, struct lfdt_span fdt)
{
    return !(ram.start & 4095) && ram.start < ram.end && ram.end - ram.start >= 21 &&
           load <= ram.start && ram.end <= top && image_size && image_size <= ram.start - load &&
           fdt.start < fdt.end && (ram.end <= fdt.start || ram.start >= fdt.end);
}

/* UEFI GetMemoryMap: require unique coverage in physical order, allowing
 * only reserved or boot services data with WB and no RP or runtime flag. */
static inline int lfdt_mapped(struct lfdt_span ram, const void *map, lfdt_u64 bytes, lfdt_u64 stride)
{
    if (!map || ram.start >= ram.end || stride < sizeof(lfdt_desc) || bytes % stride) return 0;
    lfdt_u64 next = ram.start;
    for (const unsigned char *p = map; bytes; bytes -= stride, p += stride) {
        lfdt_desc d;
        for (unsigned i = 0; i < sizeof(d); ++i) ((unsigned char *)&d)[i] = p[i];
        lfdt_u64 base = d.PhysicalStart;
        if ((base & 4095) || !d.NumberOfPages || d.NumberOfPages > (~base >> 12)) return 0;
        lfdt_u64 end = base + (d.NumberOfPages << 12);
        if (end <= ram.start || base >= ram.end) continue;
        if ((next == ram.start ? base > next : base != next) || (d.Type != 0 && d.Type != 4) ||
            (d.VirtualStart && d.VirtualStart != base) || !(d.Attribute & 8) ||
            (d.Attribute & (0x2000ULL | (1ULL << 63)))) return 0;
        next = end;
    }
    return next >= ram.end;
}

#define LFDT_SERIAL "androidboot.serialno"
#define LFDT_SPACE(c) ((c) == ' ' || (c) == '\t')

static inline int lfdt_prefix(const char *p, unsigned n, const char *key)
{
    for (unsigned i = 0; key[i]; ++i) if (i >= n || p[i] != key[i]) return 0;
    return 1;
}

static inline int lfdt_word(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/* tablet.py boot_identity permits only these state values. Both slot
 * spellings must independently identify A. Never supply a missing value. */
enum { LFDT_ID, LFDT_FLASH, LFDT_VERIFIED, LFDT_DEVICE, LFDT_SLOT, LFDT_SUFFIX };
static const struct { const char *key, *value; } lfdt_keys[] = {
    {LFDT_SERIAL, NULL}, {"androidboot.flash.locked", "0"},
    {"androidboot.verifiedbootstate", "orange"}, {"androidboot.vbmeta.device_state", "unlocked"},
    {"androidboot.slot", "a"}, {"androidboot.slot_suffix", "a"}
};
#define LFDT_KEYS (sizeof(lfdt_keys) / sizeof(*lfdt_keys))
struct lfdt_words { const char *v[LFDT_KEYS]; unsigned len[LFDT_KEYS]; };

static inline int lfdt_exact(const char *p, unsigned n, const char *word)
{
    unsigned i = 0;
    while (i < n && word[i] && p[i] == word[i]) ++i;
    return i == n && !word[i];
}

static inline int lfdt_record(struct lfdt_words *words, const char *key, unsigned k,
                              const char *v, unsigned n, int scalar)
{
    for (unsigned i = 0; i < LFDT_KEYS; ++i) {
        if (!lfdt_exact(key, k, lfdt_keys[i].key)) continue;
        if (!scalar || words->v[i]) return 0;
        if (i == LFDT_ID) {
            if (n < 4 || n > 64) return 0;
            for (unsigned j = 0; j < n; ++j) if (!lfdt_word(v[j])) return 0;
        } else {
            unsigned skip = i >= LFDT_SLOT && n && *v == '_';
            if (!lfdt_exact(v + skip, n - skip, lfdt_keys[i].value)) return 0;
        }
        words->v[i] = v;
        words->len[i] = n;
    }
    return 1;
}

/* Input is the validated, NUL-inclusive private property from lfdt_copy_bootargs. */
static inline int lfdt_cmdline(const char *args, unsigned size, struct lfdt_words *words)
{
    int flag = 0;
    if (!args || size < 2 || size > LFDT_ABL_ARGS_MAX || args[size - 1]) return 0;
    for (unsigned i = 0; i < size - 1;) {
        while (i < size - 1 && LFDT_SPACE(args[i])) ++i;
        unsigned start = i;
        while (i < size - 1 && !LFDT_SPACE(args[i])) {
            if (args[i] < '!' || args[i] > '~') return 0;
            ++i;
        }
        if (words) {
            unsigned k = start;
            while (k < i && args[k] != '=') ++k;
            unsigned v = k < i ? k + 1 : i, n = i - v;
            if (n >= 2 && args[v] == '"' && args[i-1] == '"') { ++v; n -= 2; }
            if (!lfdt_record(words, args + start, k - start, args + v, n, 1)) return 0;
        }
        if (lfdt_exact(args + start, i - start, "bootconfig")) flag = 1;
    }
    return flag;
}

static inline int lfdt_records(const char *p, unsigned n, struct lfdt_words *words)
{
    const char *end = p + n;
    while (p < end) {
        const char *e = p;
        while (e < end && *e != '\n') {
            if (*e == '\r' && e + 1 < end && e[1] == '\n') break;
            if (*e != '\t' && (*e < ' ' || *e > '~' || *e == '\\')) return 0;
            ++e;
        }
        const char *next = e == end ? e : e + (*e == '\r' ? 2 : 1);
        while (p < e && LFDT_SPACE(*p)) ++p;
        if (p == e || *p == '#') { p = next; continue; }
        const char *key = p;
        while (p < e && (lfdt_word(*p) || *p == '.')) {
            if (*p == '.' && (p == key || p[-1] == '.')) return 0;
            ++p;
        }
        if (p == key || p[-1] == '.') return 0;
        unsigned k = p - key;
        while (p < e && LFDT_SPACE(*p)) ++p;
        if (p == e || *p++ != '=') return 0;
        /* Linux __xbc_parse_value treats '=' and spaces as data. Accept
         * same-line arrays, but never consume another statement or block. */
        for (;;) {
            while (p < e && LFDT_SPACE(*p)) ++p;
            if (p == e) return 0;
            char quote = (*p == '"' || *p == '\'') ? *p++ : 0;
            const char *v = p;
            if (quote) {
                while (p < e && *p != quote) ++p;
                if (p == e) return 0;
            } else {
                while (p < e && *p != ',' && *p != '#') {
                    if (*p == '{' || *p == '}' || *p == ';') return 0;
                    ++p;
                }
                if (p == v) return 0;
            }
            const char *stop = p;
            if (quote) {
                ++p;
                while (p < e && LFDT_SPACE(*p)) ++p;
            } else {
                while (stop > v && LFDT_SPACE(stop[-1])) --stop;
            }
            int more = p < e && *p == ',';
            /* Tracked keys require one bare or double-quoted scalar. */
            if (!lfdt_record(words, key, k, v, stop - v, !more && quote != '\'')) return 0;
            if (!more) break;
            ++p;
        }
        if (p < e && *p != '#') return 0;
        p = next;
    }
    return n != 0;
}

static inline lfdt_u32 lfdt_le32(const unsigned char *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((lfdt_u32)p[3] << 24);
}

/* Linux v6.6 init/main.c and include/linux/bootconfig.h. Snapshot ends
 * exactly at initrd-end. Never search earlier bytes for another footer. */
static inline unsigned lfdt_bootconfig(const unsigned char *buf, unsigned len,
                                       struct lfdt_span ram, struct lfdt_words *words)
{
    if (!buf || len < 20 || ram.start >= ram.end || len > ram.end - ram.start ||
        !lfdt_prefix((const char *)buf + len - 12, 12, "#BOOTCONFIG\n")) return 0;
    const unsigned char *footer = buf + len - 20;
    lfdt_u32 n = lfdt_le32(footer), sum = 0;
    if (!n || n >= 32767 || n > len - 20) return 0;
    const unsigned char *text = footer - n;
    for (unsigned i = 0; i < n; ++i) sum += text[i];
    if (sum != lfdt_le32(footer + 4)) return 0;
    for (unsigned i = 0; i < 4 && n && !text[n - 1]; ++i) --n;
    return lfdt_records((const char *)text, n, words);
}

static inline int lfdt_merge_bootconfig(void *dst, lfdt_i32 chosen, const char *args, unsigned size,
                                        const unsigned char *buf, unsigned len, struct lfdt_span ram)
{
    struct lfdt_words cmd = {0}, cfg = {0};
    char line[LFDT_ABL_ARGS_MAX];
    if (!lfdt_cmdline(args, size, &cmd) || !lfdt_bootconfig(buf, len, ram, &cfg)) return -1;
    unsigned pos = 0;
    for (; pos < size - 1; ++pos) line[pos] = args[pos];
    for (unsigned i = 0; i < LFDT_KEYS; ++i) {
        if (i != LFDT_ID && cfg.v[i] && cmd.v[i]) return -1;
        if (!cfg.v[i] || cmd.v[i]) continue;
        if (i != LFDT_ID && !cmd.v[LFDT_FLASH] && !cmd.v[LFDT_VERIFIED] &&
            !cfg.v[LFDT_FLASH] && !cfg.v[LFDT_VERIFIED]) return -1;
        unsigned k = 0;
        while (lfdt_keys[i].key[k]) ++k;
        if (k + 2 + cfg.len[i] >= sizeof(line) - pos) return -1;
        line[pos++] = ' ';
        for (unsigned j = 0; j < k; ++j) line[pos++] = lfdt_keys[i].key[j];
        line[pos++] = '=';
        for (unsigned j = 0; j < cfg.len[i]; ++j) line[pos++] = cfg.v[i][j];
    }
    if (pos == size - 1) return 0;
    line[pos++] = 0;
    return lfdt_setprop(dst, chosen, "piano,abl-bootargs", line, pos);
}

static inline int linux_fdt_transplant(const void *abl_fdt, void *linux_fdt)
{
    static const char *const root_nodes[] = { "hypervisor", "ddr-regions", "memory" };
    if (!abl_fdt || !linux_fdt || lfdt_check_header(abl_fdt) != 0 || lfdt_check_header(linux_fdt) != 0) {
        return -1;
    }
    for (unsigned i = 0; i < 3u; ++i) {
        int found = 0;
        for (lfdt_i32 src = lfdt_first_subnode(abl_fdt, 0); src >= 0; src = lfdt_next_subnode(abl_fdt, src)) {
            lfdt_i32 nlen = 0;
            const char *actual = lfdt_get_name(abl_fdt, src, &nlen);
            if (actual && nlen > 0 && lfdt_node_matches(actual, root_nodes[i])) {
                found = 1;
                break;
            }
        }
        if (!found) continue;
        for (lfdt_i32 old = lfdt_subnode_offset(linux_fdt, 0, root_nodes[i]);
             old >= 0;
             old = lfdt_subnode_offset(linux_fdt, 0, root_nodes[i])) {
            int rc = lfdt_del_node(linux_fdt, old);
            if (rc < 0) return rc;
        }
        for (lfdt_i32 src = lfdt_first_subnode(abl_fdt, 0); src >= 0; src = lfdt_next_subnode(abl_fdt, src)) {
            lfdt_i32 nlen = 0;
            const char *actual = lfdt_get_name(abl_fdt, src, &nlen);
            if (!actual || nlen <= 0 || !lfdt_node_matches(actual, root_nodes[i])) continue;
            int rc = lfdt_copy_subtree(abl_fdt, src, linux_fdt, 0, actual, 0u);
            if (rc < 0) return rc;
        }
    }
    return lfdt_copy_bootargs(abl_fdt, linux_fdt);
}

/*
 * Publish the UEFI-computed installed-OS bitmap (bit STAGE0_ID_*) as a
 * big-endian u32 at /chosen/piano,installed-os in the Linux FDT.
 */
static inline int linux_fdt_set_installed_os(void *linux_fdt, lfdt_u32 installed_os)
{
    if (!linux_fdt || lfdt_check_header(linux_fdt) != 0) {
        return -1;
    }
    lfdt_i32 chosen = lfdt_subnode_offset(linux_fdt, 0, "chosen");
    if (chosen < 0) {
        chosen = lfdt_add_subnode(linux_fdt, 0, "chosen");
        if (chosen < 0) return chosen;
    }
    unsigned char be[4];
    be[0] = (unsigned char)((installed_os >> 24) & 0xFFu);
    be[1] = (unsigned char)((installed_os >> 16) & 0xFFu);
    be[2] = (unsigned char)((installed_os >> 8) & 0xFFu);
    be[3] = (unsigned char)(installed_os & 0xFFu);
    return lfdt_setprop(linux_fdt, chosen, "piano,installed-os", be, 4);
}
