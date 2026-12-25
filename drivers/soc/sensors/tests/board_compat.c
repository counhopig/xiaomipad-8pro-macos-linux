// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "AutoRotate.h"
#include "SensorsAddon.h"
#include "SensorsLoad.h"
#include "SensorsPolicy.h"
#include "SensorsRpc.h"
#include "SensorsStream.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void wr32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t float_bits(float v)
{
    uint32_t bits = 0;
    memcpy(&bits, &v, sizeof bits);
    return bits;
}

static uint32_t build_pack(uint8_t *out, uint32_t cap, const char *const *paths, uint32_t count)
{
    uint32_t name_bytes = 0;
    uint32_t name_off[16];
    assert(count <= 16);
    for (uint32_t i = 0; i < count; ++i) {
        name_off[i] = name_bytes;
        name_bytes += (uint32_t)strlen(paths[i]) + 1u;
    }
    const uint32_t table_bytes = count * SSP_ENTRY;
    const uint32_t data_off = SSP_HEADER + table_bytes + name_bytes;
    const uint32_t total = data_off + count;
    assert(total <= cap);
    memset(out, 0, total);
    memcpy(out, "SSCPACK1", 8);
    wr32(out + 8, count);
    wr32(out + 12, name_bytes);
    wr64(out + 16, total);
    uint8_t *entry = out + SSP_HEADER;
    uint8_t *names = entry + table_bytes;
    for (uint32_t i = 0; i < count; ++i) {
        wr64(entry + i * SSP_ENTRY, data_off + i);
        wr64(entry + i * SSP_ENTRY + 8, 1);
        wr32(entry + i * SSP_ENTRY + 16, name_off[i]);
        wr32(entry + i * SSP_ENTRY + 20, 0);
        memcpy(names + name_off[i], paths[i], strlen(paths[i]) + 1u);
        out[data_off + i] = 'x';
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < table_bytes + name_bytes; ++i) sum += entry[i];
    wr32(out + 24, sum);
    return total;
}

static uint32_t build_addon(uint8_t *out, uint32_t cap, const char *path)
{
    static const uint8_t payload[] = {1, 2, 3, 4};
    const uint32_t name_len = (uint32_t)strlen(path) + 1u;
    const uint32_t name_pad = (name_len + 7u) & ~7u;
    const uint32_t data_pad = (uint32_t)((sizeof payload + 7u) & ~7u);
    const uint32_t total = SA_HEADER + SA_ENTRY + name_pad + data_pad;
    assert(total <= cap);
    memset(out, 0, total);
    memcpy(out, SA_MAGIC, 8);
    wr32(out + 8, 1);
    wr32(out + 12, 0);
    wr64(out + 16, total);
    uint8_t *e = out + SA_HEADER;
    wr32(e, name_len);
    wr32(e + 4, 0600);
    wr64(e + 8, sizeof payload);
    wr64(e + 16, sizeof payload);
    memcpy(e + SA_ENTRY, path, name_len);
    memcpy(e + SA_ENTRY + name_pad, payload, sizeof payload);
    return total;
}

static void test_board_constants(void)
{
    assert(PS_CONTEXT_BANK == 3u);
    assert(PS_STREAM_A == 0x1003u && PS_STREAM_A_MASK == 0x80u);
    assert(PS_STREAM_B == 0x1043u && PS_STREAM_B_MASK == 0x20u);
    assert(PS_SMMU_BASE == 0x15000000ull && PS_SMMU_BYTES == 0x100000ull);
    assert(PS_CDSP_BASE == SM8750_DSP_MEMORY_BASE && PS_CDSP_BYTES == SM8750_DSP_MEMORY_BYTES);
    assert(PS_ARENA_DEFAULT == 0x9d200000ull);
    assert(strcmp(PS_ACCEL_AXES, "a+y+x+z") == 0);
    assert(strcmp(PS_GLINK_CHANNEL, "fastrpcglink-apps-dsp") == 0);
    assert(PS_QMI_SNS == 0x190u);
    assert(strcmp(SL_PARTITION, "macos_esp") == 0);
    assert(strlen(SL_PATH) > 0);
}

static void test_arena_reserved(void)
{
    const char *why = NULL;
    assert(ps_arena_check(PS_ARENA_DEFAULT, SSR_ARENA_BYTES, &why) == 0 && why == NULL);
    assert(ps_arena_check(SM8750_DSP_MEMORY_AUDIO, 0x1000, &why) != 0 && strstr(why, "audio slice") != NULL);
    assert(ps_arena_check(SM8750_DSP_MEMORY_SPARE, 0x1000, &why) != 0 && strstr(why, "spare slice") != NULL);
    assert(ps_arena_check(0x9cb00000ull, 0x1000, &why) != 0 && strstr(why, "cvp") != NULL);
    assert(ps_arena_check(0x9c300000ull, 0x1000, &why) != 0 && strstr(why, "video") != NULL);
    assert(ps_arena_check(0x9ed80000ull, 0x1000, &why) != 0 && strstr(why, "q6-adsp-dtb") != NULL);
    for (unsigned i = 0; i < ps_reserved_count; ++i) {
        const uint64_t page = ps_reserved[i].base & ~0xfffull;
        assert(ps_arena_check(page, 0x1000, &why) != 0 && why != NULL);
        assert(ps_reserved[i].base + ps_reserved[i].bytes <= PS_ARENA_DEFAULT ||
               ps_reserved[i].base >= PS_ARENA_DEFAULT + SSR_ARENA_BYTES);
    }
}

static void test_pack_contents_both_boards(void)
{
    static const char *const json_list_paths[] = {
        "/mnt/vendor/persist/sensors/registry/registry/a",
        "/odm/etc/sensor/config/json_list",
        "/sys/devices/soc0/soc_id",
        "/vendor/etc/sensors/sns_reg_config",
    };
    static const char *const json_lst_paths[] = {
        "/mnt/vendor/persist/sensors/registry/registry/a",
        "/odm/etc/sensors/config/json.lst",
        "/sys/devices/soc0/soc_id",
        "/vendor/etc/sensors/sns_reg_config",
    };
    uint8_t buf[2048];
    SspPack pack;
    const uint32_t expected = SL_HAS_REG_CONFIG | SL_HAS_JSON_LIST | SL_HAS_REGISTRY | SL_HAS_SOC0;

    uint32_t n = build_pack(buf, sizeof buf, json_list_paths, 4);
    assert(sl_check(buf, n, &pack) == SL_OK);
    assert(sl_contents(&pack) == expected);

    n = build_pack(buf, sizeof buf, json_lst_paths, 4);
    assert(sl_check(buf, n, &pack) == SL_OK);
    assert(sl_contents(&pack) == expected);
}

static void test_addon_paths(void)
{
    uint8_t buf[512];
    SaEntry entry;

    uint32_t n = build_addon(buf, sizeof buf, SA_PACK_PATH);
    assert(sa_find(buf, n, SA_PACK_PATH, &entry) == SA_OK);
    assert(sa_find(buf, n, SA_PACK_PATH_PIANO, &entry) == SA_NOT_FOUND);

    n = build_addon(buf, sizeof buf, SA_PACK_PATH_PIANO);
    assert(sa_find(buf, n, SA_PACK_PATH, &entry) == SA_NOT_FOUND);
    assert(sa_find(buf, n, SA_PACK_PATH_PIANO, &entry) == SA_OK);
}

static void test_orientation_and_rotate(void)
{
    SfxAxes axes, gyro, mag;
    sfx_axes_identity(&axes);
    sfx_axes_identity(&gyro);
    sfx_axes_identity(&mag);
    assert(sfx_axes_parse(PS_ACCEL_AXES, &axes, &gyro, &mag) == 0);

    static const struct { float x, y, z; int edge; } poses[] = {
        {9.81f, 0.0f, 0.0f, PS_EDGE_TOP},
        {0.0f, 9.81f, 0.0f, PS_EDGE_LEFT},
        {-9.81f, 0.0f, 0.0f, PS_EDGE_BOTTOM},
        {0.0f, -9.81f, 0.0f, PS_EDGE_RIGHT},
    };
    for (unsigned i = 0; i < 4; ++i) {
        SnoState s;
        sno_init(&s);
        const uint32_t bits[3] = {float_bits(poses[i].x), float_bits(poses[i].y), float_bits(poses[i].z)};
        int state = -1;
        for (uint64_t ms = 0; ms <= 400; ms += 40) {
            const int got = ps_accel_sample(&s, &axes, bits, ms);
            if (got >= 0) state = got;
        }
        assert(state >= 0 && ps_edge_of(state) == poses[i].edge);
    }

    ParConfig cfg;
    ParAgent agent;
    par_defaults(&cfg);
    par_init(&agent, &cfg);
    par_observed(&agent, 90, 0);
    par_cover(&agent, PAR_COVER_ATTACHED, 100);
    ParDecision d = par_step(&agent, 1100, 1);
    assert(d.apply == 0);
    par_applied(&agent, 0, 1, 1100);
    par_observed(&agent, 0, 1200);
    par_cover(&agent, PAR_COVER_DETACHED, 2000);
    par_edge(&agent, PS_EDGE_LEFT, 3600);
    assert(par_step(&agent, 3600, 1).apply == -1);
    assert(par_step(&agent, 4200, 1).apply == 90);
}

int main(void)
{
    test_board_constants();
    test_arena_reserved();
    test_pack_contents_both_boards();
    test_addon_paths();
    test_orientation_and_rotate();
    printf("PASS board_compat (%s)\n", SL_PATH);
    return 0;
}
