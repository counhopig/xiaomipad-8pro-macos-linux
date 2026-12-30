/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests for userland/menubar/StatusFormat.h. */
#include "PowerDisplayModel.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void test_net_rate_computation(void) {
    /* Zero, negative, NaN, Inf, or sub-50ms intervals return 0. */
    assert(piano_compute_net_rate(1000, 5000, 0.0) == 0);
    assert(piano_compute_net_rate(1000, 5000, 0.05) == 0);
    assert(piano_compute_net_rate(1000, 5000, -1.0) == 0);
    assert(piano_compute_net_rate(1000, 5000, NAN) == 0);
    assert(piano_compute_net_rate(1000, 5000, INFINITY) == 0);

    /* Counter reset / interface down (cur < prev) and idle (cur == prev) return 0. */
    assert(piano_compute_net_rate(5000, 1000, 1.0) == 0);
    assert(piano_compute_net_rate(5000, 5000, 1.0) == 0);
    assert(piano_compute_net_rate(UINT64_MAX, 100, 2.0) == 0);

    /* Standard 64-bit deltas including > 4 GiB without 32-bit wraparound. */
    assert(piano_compute_net_rate(1000, 3048, 2.0) == 1024);
    assert(piano_compute_net_rate(0, 1500, 2.0) == 750);
    uint64_t five_gib = 5ULL * 1024ULL * 1024ULL * 1024ULL;
    assert(piano_compute_net_rate(1024, 1024 + five_gib, 5.0) == 1024ULL * 1024ULL * 1024ULL);

    /* Extreme rate near UINT64_MAX does not overflow UBSan float-to-int cast. */
    assert(piano_compute_net_rate(0, UINT64_MAX, 0.1) == UINT64_MAX);
}

static void test_net_rate_formatting(void) {
    char buf[32];

    /* Null / zero-capacity buffer safety. */
    assert(strcmp(piano_format_net_rate(1024, NULL, 0), "") == 0);
    assert(strcmp(piano_format_net_rate(1024, buf, 0), "") == 0);

    /* < 512 B/s noise suppression -> "0 KiB/s". */
    assert(strcmp(piano_format_net_rate(0, buf, sizeof(buf)), "0 KiB/s") == 0);
    assert(strcmp(piano_format_net_rate(1, buf, sizeof(buf)), "0 KiB/s") == 0);
    assert(strcmp(piano_format_net_rate(511, buf, sizeof(buf)), "0 KiB/s") == 0);

    /* 512 B/s .. < 1000*1024 B/s -> rounded integer KiB/s (1..999 KiB/s, width <= 9). */
    assert(strcmp(piano_format_net_rate(512, buf, sizeof(buf)), "1 KiB/s") == 0);
    assert(strcmp(piano_format_net_rate(1024, buf, sizeof(buf)), "1 KiB/s") == 0);
    assert(strcmp(piano_format_net_rate(1535, buf, sizeof(buf)), "1 KiB/s") == 0);
    assert(strcmp(piano_format_net_rate(1536, buf, sizeof(buf)), "2 KiB/s") == 0);
    assert(strcmp(piano_format_net_rate(18ULL * 1024ULL, buf, sizeof(buf)), "18 KiB/s") == 0);
    assert(strcmp(piano_format_net_rate(999ULL * 1024ULL, buf, sizeof(buf)), "999 KiB/s") == 0);
    assert(strlen(buf) == 9);

    /* Near 1000 KiB/s promotes to 1.0 MiB/s so "1000 KiB/s" (10 chars) is never emitted. */
    assert(strcmp(piano_format_net_rate(999ULL * 1024ULL + 600ULL, buf, sizeof(buf)), "1.0 MiB/s") == 0);
    assert(strlen(buf) == 9);
    assert(strcmp(piano_format_net_rate(1000ULL * 1024ULL, buf, sizeof(buf)), "1.0 MiB/s") == 0);
    assert(strcmp(piano_format_net_rate(1024ULL * 1024ULL, buf, sizeof(buf)), "1.0 MiB/s") == 0);

    /* < 100 MiB/s -> "%.1f MiB/s". */
    const uint64_t mib = 1024ULL * 1024ULL;
    assert(strcmp(piano_format_net_rate((uint64_t)(4.2 * (double)mib + 0.5), buf, sizeof(buf)), "4.2 MiB/s") == 0);
    assert(strcmp(piano_format_net_rate((uint64_t)(98.5 * (double)mib + 0.5), buf, sizeof(buf)), "98.5 MiB/s") == 0);
    assert(strcmp(piano_format_net_rate((uint64_t)(99.96 * (double)mib), buf, sizeof(buf)), "100 MiB/s") == 0);

    /* 100 MiB/s .. < 1024 MiB/s -> "%u MiB/s". */
    assert(strcmp(piano_format_net_rate(100ULL * mib, buf, sizeof(buf)), "100 MiB/s") == 0);
    assert(strcmp(piano_format_net_rate(125ULL * mib, buf, sizeof(buf)), "125 MiB/s") == 0);
    assert(strcmp(piano_format_net_rate(1023ULL * mib, buf, sizeof(buf)), "1023 MiB/s") == 0);
    assert(strcmp(piano_format_net_rate((uint64_t)(1023.7 * (double)mib), buf, sizeof(buf)), "1.00 GiB/s") == 0);

    /* >= 1 GiB/s -> "%.2f GiB/s". */
    const uint64_t gib = 1024ULL * mib;
    assert(strcmp(piano_format_net_rate(gib, buf, sizeof(buf)), "1.00 GiB/s") == 0);
    assert(strcmp(piano_format_net_rate((uint64_t)(2.45 * (double)gib + 0.5), buf, sizeof(buf)), "2.45 GiB/s") == 0);
}

static void test_refresh_interval_clamping(void) {
    assert(piano_clamp_refresh_interval(0.0) == 2.0);
    assert(piano_clamp_refresh_interval(-3.0) == 2.0);
    assert(piano_clamp_refresh_interval(NAN) == 2.0);
    assert(piano_clamp_refresh_interval(-INFINITY) == 2.0);
    assert(piano_clamp_refresh_interval(INFINITY) == 10.0);

    assert(piano_clamp_refresh_interval(0.3) == 1.0);
    assert(piano_clamp_refresh_interval(1.0) == 1.0);
    assert(piano_clamp_refresh_interval(1.4) == 1.0);
    assert(piano_clamp_refresh_interval(1.6) == 2.0);
    assert(piano_clamp_refresh_interval(2.0) == 2.0);
    assert(piano_clamp_refresh_interval(3.4) == 2.0);
    assert(piano_clamp_refresh_interval(3.6) == 5.0);
    assert(piano_clamp_refresh_interval(5.0) == 5.0);
    assert(piano_clamp_refresh_interval(7.4) == 5.0);
    assert(piano_clamp_refresh_interval(7.6) == 10.0);
    assert(piano_clamp_refresh_interval(10.0) == 10.0);
    assert(piano_clamp_refresh_interval(60.0) == 10.0);
}

static void test_sparkline_ring_and_helpers(void) {
    double ring[kPianoSparklineCap];
    unsigned count = 0;

    /* Safe no-ops on null or zero capacity. */
    piano_sparkline_push(NULL, kPianoSparklineCap, &count, 10.0);
    piano_sparkline_push(ring, 0, &count, 10.0);
    piano_sparkline_push(ring, kPianoSparklineCap, NULL, 10.0);
    assert(count == 0);

    /* Invalid / negative values clamp to 0.0. */
    piano_sparkline_push(ring, kPianoSparklineCap, &count, -15.0);
    piano_sparkline_push(ring, kPianoSparklineCap, &count, NAN);
    piano_sparkline_push(ring, kPianoSparklineCap, &count, INFINITY);
    assert(count == 3);
    assert(ring[0] == 0.0 && ring[1] == 0.0 && ring[2] == 0.0);

    /* Fill past 28 samples and verify FIFO shift ordering. */
    count = 0;
    for (unsigned i = 1; i <= 35; ++i) {
        piano_sparkline_push(ring, kPianoSparklineCap, &count, (double)i);
        assert(count == (i < kPianoSparklineCap ? i : kPianoSparklineCap));
    }
    assert(count == 28);
    for (unsigned i = 0; i < 28; ++i) {
        assert(ring[i] == (double)(i + 8));
    }
    assert(piano_sparkline_peak(ring, count, 10.0) == 35.0);
    assert(piano_sparkline_peak(ring, count, 65536.0) == 65536.0);

    /* Cap == 1 edge case. */
    double single = 0.0;
    unsigned sc = 0;
    piano_sparkline_push(&single, 1, &sc, 42.0);
    assert(sc == 1 && single == 42.0);
    piano_sparkline_push(&single, 1, &sc, 99.0);
    assert(sc == 1 && single == 99.0);

    /* Percent clamping. */
    assert(piano_clamp_percent(-1.0) == 0.0);
    assert(piano_clamp_percent(NAN) == 0.0);
    assert(piano_clamp_percent(42.5) == 42.5);
    assert(piano_clamp_percent(140.0) == 100.0);

    /* Interface double-count exclusion. */
    assert(!piano_is_counted_net_interface(NULL));
    assert(!piano_is_counted_net_interface(""));
    assert(!piano_is_counted_net_interface("lo0"));
    assert(!piano_is_counted_net_interface("utun0"));
    assert(!piano_is_counted_net_interface("awdl0"));
    assert(!piano_is_counted_net_interface("llw0"));
    assert(!piano_is_counted_net_interface("bridge0"));
    assert(!piano_is_counted_net_interface("anpi0"));
    assert(!piano_is_counted_net_interface("ap1"));
    assert(!piano_is_counted_net_interface("gif0"));
    assert(!piano_is_counted_net_interface("stf0"));
    assert(!piano_is_counted_net_interface("pktap0"));
    assert(!piano_is_counted_net_interface("ipsec0"));
    assert(!piano_is_counted_net_interface("XHC0"));
    assert(piano_is_counted_net_interface("en0"));
    assert(piano_is_counted_net_interface("en1"));
    assert(piano_is_counted_net_interface("pdp_ip0"));
    assert(piano_is_counted_net_interface("usb0"));
}

static size_t append_fake_rtmsg(uint8_t *dst, uint16_t msglen, uint8_t type,
                                size_t hdr_size, uint8_t af_link,
                                const char *ifname, uint64_t ibytes, uint64_t obytes) {
    memset(dst, 0, msglen);
    memcpy(dst, &msglen, sizeof(msglen));
    dst[2] = 5; /* RTM_VERSION */
    dst[3] = type;
    if (ifname && msglen >= hdr_size + 8u + strlen(ifname)) {
        /* Store 64-bit byte counters inside the synthetic if_msghdr2 body. */
        memcpy(dst + 40u, &ibytes, sizeof(ibytes));
        memcpy(dst + 48u, &obytes, sizeof(obytes));
        /* Synthetic sockaddr_dl: sdl_len(0), sdl_family(1), sdl_index(2..3),
         * sdl_type(4), sdl_nlen(5), sdl_alen(6), sdl_slen(7), sdl_data(8..). */
        uint8_t nlen = (uint8_t)strlen(ifname);
        dst[hdr_size + 0u] = (uint8_t)(8u + nlen);
        dst[hdr_size + 1u] = af_link;
        dst[hdr_size + 5u] = nlen;
        memcpy(dst + hdr_size + 8u, ifname, nlen);
    }
    return msglen;
}

static void test_rt_iflist2_heterogeneous_records(void) {
    /* Mirrors Darwin NET_RT_IFLIST2 layout:
     * [180-byte RTM_IFINFO2 lo0] + [36-byte RTM_NEWMADDR2] +
     * [60-byte RTM_NEWADDR] + [180-byte RTM_IFINFO2 en1]. */
    enum {
        kFakeIfInfo2    = 0x12,
        kFakeNewAddr    = 0x0c,
        kFakeNewMAddr2  = 0x13,
        kFakeHdrSize    = 160,
        kFakeAfLink     = 18,
    };
    uint8_t wire[512];
    size_t total = 0;
    total += append_fake_rtmsg(wire + total, 180, kFakeIfInfo2, kFakeHdrSize, kFakeAfLink,
                               "lo0", 999999ULL, 888888ULL);
    total += append_fake_rtmsg(wire + total, 36, kFakeNewMAddr2, 0, 0, NULL, 0, 0);
    total += append_fake_rtmsg(wire + total, 60, kFakeNewAddr, 0, 0, NULL, 0, 0);
    total += append_fake_rtmsg(wire + total, 180, kFakeIfInfo2, kFakeHdrSize, kFakeAfLink,
                               "en1", 123456789ULL, 9876543ULL);
    assert(total == 456);

    size_t off = 0;
    unsigned records_seen = 0;
    unsigned counted_ifs = 0;
    uint64_t rx_sum = 0;
    uint64_t tx_sum = 0;
    char last_counted[16] = {0};
    PianoRtMsgView view;

    while (piano_rtmsg_next(wire, total, &off, &view)) {
        ++records_seen;
        if (view.type == kFakeIfInfo2) {
            char ifname[16];
            bool ok = piano_extract_rt_ifname(view.payload, view.msglen,
                                              kFakeHdrSize, 1u, 5u, 8u, kFakeAfLink,
                                              ifname, sizeof(ifname));
            assert(ok);
            if (piano_is_counted_net_interface(ifname)) {
                uint64_t ib = 0, ob = 0;
                memcpy(&ib, view.payload + 40u, sizeof(ib));
                memcpy(&ob, view.payload + 48u, sizeof(ob));
                rx_sum += ib;
                tx_sum += ob;
                ++counted_ifs;
                snprintf(last_counted, sizeof(last_counted), "%s", ifname);
            }
        }
    }

    assert(off == total);
    assert(records_seen == 4);
    assert(counted_ifs == 1);
    assert(strcmp(last_counted, "en1") == 0);
    assert(rx_sum == 123456789ULL);
    assert(tx_sum == 9876543ULL);

    /* Uptime formatters (minutes, hours, days, zero-safety). */
    char up[32];
    assert(strcmp(piano_format_uptime_en(0, NULL, 0), "") == 0);
    assert(strcmp(piano_format_uptime_en(15, up, sizeof(up)), "<1 min") == 0);
    assert(strcmp(piano_format_uptime_en(3720, up, sizeof(up)), "1h 2m") == 0);
    assert(strcmp(piano_format_uptime_en(90000, up, sizeof(up)), "1d 1h") == 0);
    assert(strcmp(piano_format_uptime_zh(15, up, sizeof(up)), "<1 分钟") == 0);
    assert(strcmp(piano_format_uptime_zh(3720, up, sizeof(up)), "1 小时 2 分") == 0);
    assert(strcmp(piano_format_uptime_zh(90000, up, sizeof(up)), "1 天 1 小时") == 0);

    /* Malformed msglen < 4 or truncated tail terminates cleanly without over-read. */
    uint8_t bad_zero[8] = { 0, 0, 5, kFakeIfInfo2, 0, 0, 0, 0 };
    size_t bad_off = 0;
    assert(!piano_rtmsg_next(bad_zero, sizeof(bad_zero), &bad_off, &view));

    uint8_t bad_trunc[16];
    uint16_t oversize = 64;
    memset(bad_trunc, 0, sizeof(bad_trunc));
    memcpy(bad_trunc, &oversize, sizeof(oversize));
    bad_off = 0;
    assert(!piano_rtmsg_next(bad_trunc, sizeof(bad_trunc), &bad_off, &view));
}

static void test_bar_layer_commit_plan(void) {
    PianoBarLayerState st;
    memset(&st, 0, sizeof(st));

    /* Invalid dimensions/scale on initial commit must not poison state. */
    assert(!piano_bar_should_render(&st, false, false, 0.0));
    assert(!piano_bar_should_render(&st, false, false, NAN));
    assert(!piano_bar_commit_needs_resize(&st, NAN, 2.0));
    assert(!piano_bar_commit_needs_resize(&st, 0.0, 2.0));
    assert(!piano_bar_commit_needs_resize(&st, 172.0, 0.5));
    assert(!st.committed);

    /* Initial valid commit resizes statusItem.length once. */
    assert(piano_bar_should_render(&st, true, true, 2.0));
    assert(piano_bar_commit_needs_resize(&st, 172.0, 2.0));
    assert(st.committed && st.width == 172.0 && st.scale == 2.0);

    /* Identical tick skips rendering completely. */
    assert(!piano_bar_should_render(&st, true, true, 2.0));

    /* Steady-state 2s metric tick at the same integer width: re-render contents
     * only, never resize statusItem.length. */
    assert(piano_bar_should_render(&st, false, true, 2.0));
    assert(!piano_bar_commit_needs_resize(&st, 172.0, 2.0));

    /* Light/Dark appearance change or backing scale change forces re-render
     * even with an unchanged metric signature, without resizing same width. */
    assert(piano_bar_should_render(&st, true, false, 2.0));
    assert(piano_bar_should_render(&st, true, true, 1.0));
    assert(!piano_bar_commit_needs_resize(&st, 172.0, 1.0));
    assert(st.scale == 1.0);

    /* Width change (e.g. Customize toggles item) requests a statusItem resize. */
    assert(piano_bar_commit_needs_resize(&st, 210.0, 1.0));
    assert(st.width == 210.0);
}

static void test_power_sources(void) {
    // Adapter metadata without an input current. A missing battery sample also differs from zero.
    StatusPowerTelemetry p = {.contractMv = 9000, .contractMa = 3000};
    StatusPowerDisplay d = status_power_display(true, p);
    assert(d.source == StatusPowerUnknown && !d.showContract && !d.showLoad);
    p.contractKnown = true;
    d = status_power_display(true, p);
    assert(d.source == StatusPowerUnknown && d.showContract && !d.showLoad);
    p.contractMa = 0;
    assert(!status_power_display(true, p).showContract);
    p.contractMa = 3000;
    p.batteryKnown = true;
    d = status_power_display(true, p);
    assert(d.source == StatusPowerNet && d.watts == 0.0);
    p.batteryMw = 3000;
    d = status_power_display(true, p);
    assert(d.source == StatusPowerNet && d.watts == 3.0 && !d.showLoad);

    // Inject a spurious load equal to the discharge. Without IBUS it cannot describe total draw.
    p.batteryMw = -3000;
    p.loadMw = 3000;
    d = status_power_display(true, p);
    assert(d.source == StatusPowerNet && d.watts == -3.0 && !d.showLoad);
    d = status_power_display(false, p);
    assert(d.source == StatusPowerLoad && d.watts == 3.0 && d.showLoad && !d.showContract);

    // Actual input can be 3 W too, or 20 W while the battery reports a net loss.
    p.inputMw = 3000;
    p.loadMw = 6000;
    d = status_power_display(true, p);
    assert(d.source == StatusPowerInput && d.watts == 3.0 && d.showLoad && !d.showContract);
    p.inputMw = 20000;
    p.batteryMw = -2000;
    p.loadMw = 22000;
    d = status_power_display(true, p);
    assert(d.source == StatusPowerInput && d.watts == 20.0 && d.showLoad && !d.showContract);
    p.loadMw = 0;
    assert(!status_power_display(true, p).showLoad);
    d = status_power_display(false, p);
    assert(d.source == StatusPowerNet && d.watts == -2.0 && !d.showContract);
    p.batteryMw = INT64_MIN;
    assert(status_power_display(false, p).watts < 0.0);
}

static void test_popover_debounce(void) {
    const uint64_t window = 150000000ULL;
    assert(!piano_popover_click_debounced(0, 1000ULL, window));
    assert(!piano_popover_click_debounced(500000000ULL, 400000000ULL, window));
    assert(piano_popover_click_debounced(500000000ULL, 500000000ULL, window));
    assert(piano_popover_click_debounced(500000000ULL, 649999999ULL, window));
    assert(!piano_popover_click_debounced(500000000ULL, 650000000ULL, window));
    assert(!piano_popover_click_debounced(500000000ULL, 900000000ULL, window));
}

static PianoPowerSample attached(void) {
    return (PianoPowerSample){
        .valid = true, .sourceKnown = true, .online = true, .external = true, .effectiveKnown = true,
        .controlsKnown = true, .policyKnown = true, .chargingKnown = true, .fullKnown = true,
        .mode = "active", .state = "idle", .hvMode = "5v", .hvMv = 5000, .expectedMa = 100,
        .charging = true, .systemVoltageInMv = 5000, .systemCurrentInMa = 1000,
        .percentValid = true, .percent = 75, .timesValid = true, .timeToFullMin = 17, .timeToEmptyMin = 93,
        .telemetry = {.batteryKnown = true, .inputMw = 5000, .batteryMw = 2000, .loadMw = 3000}
    };
}

static void test_charge_paths(void) {
    PianoPowerSample p = attached();
    PowerDisplayModel d = status_resolve(&p);
    assert(d.glyph == GlyphExternal && d.battery == BatteryCharging && d.etaMinutes == 17);
    assert(d.path == PathUnknown && !d.showVote && d.measured.source == StatusPowerInput);
    assert(d.measured.watts == 5 && d.measured.showLoad);
    const char *types[] = {"USB", "SDP", "CDP", "DCP", "Float", "QC", "QC", "QC",
                           "QC", "Type-C", "PD", "PD", "PD", "USB", "USB", "OCP"};
    for (unsigned i = 0; i < sizeof(types) / sizeof(*types); ++i) {
        p.typeRaw = i;
        assert(!strcmp(status_resolve(&p).adapter, types[i]));
    }
    p.requestKnown = true;
    p.inputLimitRequestMa = 100;
    p.supervised = true;
    assert(!status_resolve(&p).showVote);
    p.expectedMa = 2000;
    p.inputLimitRequestMa = 1500;
    strcpy(p.state, "supervising");
    d = status_resolve(&p);
    assert(d.path == PathBuck && d.requested && d.voteMa == 1500 && d.showVote);
    p.requestKnown = false;
    assert(status_resolve(&p).voteMa == 2000);
    const char *states[] = {"idle", "raising", "ramp", "restoring", "inhibited", "verifying", "asking-12v", "unanswered"};
    for (size_t i = 0; i < sizeof(states) / sizeof(*states); ++i) {
        strcpy(p.state, states[i]);
        assert(!status_resolve(&p).showVote && status_resolve(&p).glyph != GlyphFast);
    }
    p.hvOwned = true;
    const char *modes[] = {"fixed", "pps", "qc", "fixed12"};
    const char *controls[] = {"supervising-9v", "supervising-pps", "supervising-qc", "supervising-12v"};
    const char *protocols[] = {"PD", "PPS", "QC", "PD"};
    for (unsigned i = 0; i < 4; ++i) {
        strcpy(p.hvMode, modes[i]);
        strcpy(p.state, controls[i]);
        p.hvMv = p.systemVoltageInMv = i == 3 ? 12000 : 9000;
        p.telemetry.inputMw = p.hvMv;
        d = status_resolve(&p);
        assert(d.path == PathHV && !strcmp(d.protocol, protocols[i]));
        assert(d.glyph == GlyphFast && d.showVote && d.measured.watts == (i == 3 ? 12 : 9));
    }
    p.systemVoltageInMv = 5000;
    d = status_resolve(&p);
    assert(d.path != PathHV && d.glyph == GlyphExternal && !d.showVote);
    p.systemVoltageInMv = p.hvMv;
    bool *failures[] = {&p.inhibited, &p.hvFailed, &p.ppsFailed, &p.bypassFailed, &p.unanswered};
    for (unsigned i = 0; i < 5; ++i) {
        *failures[i] = true;
        d = status_resolve(&p);
        assert(!d.showVote && d.glyph == GlyphExternal && d.path != PathHV);
        *failures[i] = false;
    }
    strcpy(p.mode, "observe");
    assert(!status_resolve(&p).showVote && !status_resolve(&p).writable);
    strcpy(p.mode, "off");
    assert(!status_resolve(&p).showVote && !status_resolve(&p).writable);
    strcpy(p.mode, "active");
    p.hvOwned = false;
    assert(!status_resolve(&p).showVote && status_resolve(&p).glyph == GlyphExternal);

    p.systemCurrentInMa = 0;
    p.telemetry.inputMw = 0;
    p.telemetry.contractKnown = true;
    p.telemetry.contractMv = 12000;
    p.telemetry.contractMa = 2000;
    d = status_resolve(&p);
    assert(d.measured.source == StatusPowerNet && d.measured.watts == 2);
    assert(d.measured.showContract && !d.measured.showLoad);
    p.telemetry.batteryKnown = false;
    assert(status_resolve(&p).measured.source == StatusPowerUnknown);
}

static void test_bypass_and_freshness(void) {
    PianoPowerSample p = attached();
    p.chargeLimitPct = 80;
    assert(!status_resolve(&p).etaMinutes && status_resolve(&p).segment == 1);
    p.chargeLimitPct = 85;
    assert(!status_resolve(&p).etaMinutes && status_resolve(&p).segment == 2);
    p.chargeLimitPct = 75;
    assert(status_resolve(&p).writable && status_resolve(&p).segment == -1);
    p.chargeLimitPct = 0;
    p.charging = false;
    p.fullyCharged = true;
    p.telemetry.batteryMw = 0;
    assert(status_resolve(&p).battery == BatteryFull && !status_resolve(&p).etaMinutes);
    p.bypassActive = true;
    p.supervised = true;
    strcpy(p.state, "entering-bypass");
    strcpy(p.bypassReason, "full");
    assert(status_resolve(&p).bypass == BypassPending);
    strcpy(p.state, "bypass");
    assert(status_resolve(&p).bypass == BypassFull && status_resolve(&p).battery == BatteryBypass);
    strcpy(p.bypassReason, "thermal");
    assert(status_resolve(&p).bypass == BypassThermal);
    strcpy(p.bypassReason, "limit");
    assert(status_resolve(&p).bypass == BypassPending);
    p.chargeLimitPct = 80;
    assert(status_resolve(&p).bypass == BypassLimit);
    strcpy(p.bypassReason, "none");
    assert(status_resolve(&p).bypass == BypassPending);
    strcpy(p.bypassReason, "manual");
    p.manualBypass = true;
    assert(status_resolve(&p).segment == -1);
    p.chargeLimitPct = 0;
    assert(status_resolve(&p).bypass == BypassManual && status_resolve(&p).segment == 3);
    p.charging = true;
    assert(status_resolve(&p).bypass == BypassPending && status_resolve(&p).battery == BatteryCharging);
    p.charging = false;
    p.inhibited = true;
    assert(status_resolve(&p).bypass == BypassInhibited);
    p.inhibited = false;
    p.bypassFailed = true;
    assert(status_resolve(&p).bypass == BypassFailed && status_resolve(&p).battery != BatteryBypass);
    p.bypassFailed = p.bypassActive = p.manualBypass = false;
    p.limitHeld = true;
    assert(status_resolve(&p).bypass == BypassHeld);
    p = attached();
    p.charging = false;
    p.telemetry.batteryMw = -3000;
    PowerDisplayModel d = status_resolve(&p);
    assert(d.battery == BatteryDraining && d.etaMinutes == 93 && d.glyph == GlyphBattery);
    p.percent = 2;
    p.external = false;
    d = status_resolve(&p);
    assert(d.glyph == GlyphBattery);
    assert(d.low && d.reserve && d.measured.source == StatusPowerInput && d.etaMinutes == 93);
    p.online = false;
    d = status_resolve(&p);
    assert(d.glyph == GlyphBattery && d.battery == BatteryOffline && d.measured.source == StatusPowerLoad);
    assert(!d.showVote && !d.adapter && d.measured.watts == 3 && d.etaMinutes == 93);
    p.valid = false;
    d = status_resolve(&p);
    assert(d.glyph == GlyphUnknown && d.measured.source == StatusPowerUnknown && !d.writable);
    p.valid = true;
    p.sourceKnown = false;
    d = status_resolve(&p);
    assert(d.glyph == GlyphUnknown && !d.measured.showLoad && !d.etaMinutes);
    p = attached();
    assert(status_resolve(&p).glyph == GlyphExternal);
    assert(status_fresh(100, 9900) && !status_fresh(100, 10100) && !status_fresh(101, 100));
}

static void test_connection_and_alarms(void) {
    PianoPowerSample p = attached();
    p.voltageValid = p.amperageValid = p.thermalValid = true;
    p.voltageMv = 4000;
    p.amperageMa = 500;
    p.telemetry.contractKnown = p.requestKnown = p.supervised = true;
    p.telemetry.contractMv = p.systemVoltageInMv = p.telemetry.inputMw = 9000;
    p.telemetry.contractMa = 2000;
    p.telemetry.loadMw = 7000;
    assert(status_connector(&p, 10000, 10200, 10100, true, true) == ConnectorSink);
    assert(status_connector(&p, 10000, 10200, 10100, false, false) == ConnectorUnknown);
    assert(status_resolve(&p).measured.watts == 9);
    assert(status_connector(&p, 10000, 10200, 10100, true, false) == ConnectorConflict);
    PowerDisplayModel d = status_resolve(&p);
    assert(!p.sourceKnown && !p.online && !p.charging && !p.chargingKnown && !p.fullyCharged);
    assert(!p.telemetry.inputMw && !p.telemetry.loadMw && !p.telemetry.contractKnown && !p.requestKnown);
    assert(!p.systemVoltageInMv && !p.systemCurrentInMa && !d.showVote && !d.etaMinutes);
    assert(!d.writable && !d.measured.showContract && !d.measured.showLoad);
    assert(p.percentValid && p.percent == 75 && p.voltageValid && p.voltageMv == 4000 && p.amperageMa == 500);
    assert(d.battery == BatteryUnknown && d.measured.source == StatusPowerNet && d.measured.watts == 2);
    p.warn = true;
    assert(status_resolve(&p).low);
    p.warn = false;
    p.critical = true;
    assert(status_resolve(&p).low);
    p = attached();
    assert(status_connector(&p, 19000, 20000, 1000, true, false) == ConnectorUnknown && p.online);
    p.online = false;
    assert(status_connector(&p, 19000, 20000, 19500, true, true) == ConnectorConflict);
    assert(!p.telemetry.loadMw && !p.sourceKnown);
    p = attached();
    p.pack[0] = status_pack(true, 0, 4000, -1000);
    p.pack[1] = status_pack(true, 0, 3800, 500);
    assert(!status_packs_match(&p));
    p.telemetry.batteryMw = -2100;
    assert(status_packs_match(&p));
    ++p.pack[0].ma;
    assert(!status_packs_match(&p));
}

static void test_manual_inhibition_and_flows(void) {
    PianoPowerSample p = attached();
    p.chargeLimitPct = 75;
    p.manualBypass = true;
    assert(status_resolve(&p).segment == -1);
    assert(status_resolve(&p).bypass == BypassUnconfirmed);
    p.percent = 21;
    p.dualPackValid = true;
    p.pack[0] = (GaugePack){.valid = true, .socValid = true, .soc = 19};
    p.pack[1] = (GaugePack){.valid = true, .socValid = true, .soc = 23};
    assert(status_resolve(&p).bypass == BypassInhibited);
    p.pack[0].soc = p.pack[1].soc = 20;
    assert(status_resolve(&p).bypass == BypassUnconfirmed);
    p.pack[0].soc = 25;
    p.pack[1].soc = 24;
    assert(status_resolve(&p).bypass == BypassUnconfirmed);
    p.pack[1].soc = 25;
    assert(status_resolve(&p).bypass == BypassPending);
    p.inhibited = true;
    assert(status_resolve(&p).bypass == BypassInhibited);
    p.inhibited = p.charging = false;
    p.bypassActive = p.supervised = true;
    strcpy(p.state, "bypass");
    strcpy(p.bypassReason, "limit");
    p.telemetry.batteryMw = -4;
    PowerDisplayModel d = status_resolve(&p);
    assert(d.battery == BatteryBypass && d.bypass == BypassLimit && p.telemetry.batteryMw == -4);
    p.bypassFailed = true;
    d = status_resolve(&p);
    assert(d.bypass == BypassFailed && d.battery != BatteryBypass && p.telemetry.batteryMw == -4);
    p.critical = true;
    p.external = false;
    d = status_resolve(&p);
    assert(d.battery == BatteryDraining && d.reserve && d.low && d.bypass == BypassFailed);
}

static void test_hold_windows(void) {
    const struct {
        unsigned target, low, high;
        const char *mode, *state;
        PathStatus path;
    } cases[] = {
        {5000, 4500, 5500, "5v", "supervising", PathBuck},
        {9000, 7800, 10200, "fixed", "supervising-9v", PathHV},
        {12000, 10800, 13200, "fixed12", "supervising-12v", PathHV},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        PianoPowerSample p = attached();
        p.supervised = true;
        p.hvOwned = i != 0;
        p.expectedMa = 1000;
        p.hvMv = cases[i].target;
        strcpy(p.hvMode, cases[i].mode);
        strcpy(p.state, cases[i].state);
        unsigned points[] = {cases[i].low - 1, cases[i].low, cases[i].low + 100, cases[i].high, cases[i].high + 1};
        for (unsigned j = 0; j < 5; ++j) {
            p.systemVoltageInMv = points[j];
            PowerDisplayModel d = status_resolve(&p);
            bool inRange = j != 0 && j != 4;
            assert((d.path == cases[i].path) == inRange && d.showVote == inRange);
        }
        strcpy(p.state, "raising");
        p.systemVoltageInMv = cases[i].target;
        assert(!status_resolve(&p).showVote);
    }
}

static void test_pump_provenance(void) {
    PianoPowerSample p = attached();
    p.telemetry = (StatusPowerTelemetry){.batteryKnown = true, .inputMw = 20000, .batteryMw = 15000, .loadMw = 5000};
    p.pumpPresent = p.pumpKnown = p.pumpEnabled = p.pumpSwitching = true;
    p.adcValid = true;
    p.pumpVbusMv = 9303;
    p.pumpIbusMa = 3680;
    strcpy(p.pumpState, "opening");
    assert(status_resolve(&p).pump == PumpOpening && status_resolve(&p).glyph == GlyphExternal);
    strcpy(p.pumpState, "cc");
    p.faults = 4;
    strcpy(p.exitReason, "pump-fault");
    PowerDisplayModel d = status_resolve(&p);
    assert(d.glyph == GlyphFast && d.pump == PumpRunning && !strcmp(d.protocol, "SC8541 2:1"));
    assert(d.pumpWattsKnown && d.pumpMw == 34235);
    assert(d.measured.watts == 20 && p.telemetry.inputMw == 20000 && p.telemetry.loadMw == 5000);
    strcpy(p.pumpState, "cv");
    strcpy(p.hvMode, "pps");
    strcpy(p.state, "supervising-pps");
    p.hvMv = p.systemVoltageInMv = 9000;
    p.hvOwned = p.supervised = true;
    assert(!strcmp(status_resolve(&p).protocol, "PPS 2:1"));
    p.mippsVerified = true;
    assert(!strcmp(status_resolve(&p).protocol, "MiPPS 2:1"));
    p.adcValid = false;
    assert(!status_resolve(&p).pumpWattsKnown);
    p.adcValid = true;
    p.pumpIbusMa = 0;
    assert(status_resolve(&p).pumpWattsKnown && status_resolve(&p).pumpMw == 0);
    p.pumpIbusMa = 3680;
    p.telemetry.inputMw = 0;
    assert(status_resolve(&p).measured.source == StatusPowerNet && !status_resolve(&p).measured.showLoad);
    bool *requirements[] = {&p.pumpPresent, &p.pumpEnabled, &p.pumpSwitching, &p.pumpKnown};
    p.hvOwned = false;
    for (unsigned i = 0; i < 4; ++i) {
        *requirements[i] = false;
        assert(status_resolve(&p).pump != PumpRunning && status_resolve(&p).glyph == GlyphExternal);
        *requirements[i] = true;
    }
    p.hwFaultLatched = true;
    assert(status_resolve(&p).pump == PumpFault && status_resolve(&p).glyph == GlyphExternal);
    p.hwFaultLatched = false;
    p.pumpLost = true;
    assert(status_resolve(&p).pump == PumpLost && status_resolve(&p).glyph == GlyphExternal);
    p.pumpLost = false;
    strcpy(p.pumpState, "stopping");
    assert(status_resolve(&p).pump == PumpStopping && status_resolve(&p).glyph == GlyphExternal);
    strcpy(p.pumpState, "latched");
    assert(status_resolve(&p).pump == PumpLatched && status_resolve(&p).glyph == GlyphExternal);
    strcpy(p.pumpState, "fault");
    assert(status_resolve(&p).pump == PumpFault);
    p.online = false;
    assert(status_resolve(&p).glyph == GlyphBattery && status_resolve(&p).pump == PumpOff);
}

static void test_controls_and_units(void) {
    PianoPowerSample p = attached();
    for (int mask = 0; mask < 8; ++mask)
        assert(status_suspended(mask & 1, mask & 2, !(mask & 4)) == (mask != 0));
    ActionGate charge = 0, boot = 0;
    ActionTicket early = action_begin(&charge, 0), latest = action_begin(&charge, 1);
    ActionTicket reboot = action_begin(&boot, 1);
    assert(!action_allowed(early, 2) && action_allowed(latest, 2) && action_allowed(reboot, 2));
    action_cancel(&charge);
    action_cancel(&boot);
    assert(!action_allowed(latest, 2) && !action_allowed(reboot, 2));
    reboot = action_begin(&boot, 3);
    ActionTicket clear = action_begin(&boot, 4);
    assert(!action_allowed(reboot, 5) && action_allowed(clear, 5) && !action_allowed(clear, 14));
    assert(mailbox_current(3, 7, 3, 7));
    assert(!mailbox_current(2, 7, 3, 7) && !mailbox_current(3, 6, 3, 7));
    latest = action_begin(&charge, 5);
    ChargeIntent intent = status_begin_charge(latest, 85, false);
    assert(status_write_result(&intent, latest.generation, -42, 6));
    assert(intent.error == -42 && !intent.pending && !intent.accepted);
    latest = action_begin(&charge, 6);
    intent = status_begin_charge(latest, 80, false);
    assert(!status_write_result(&intent, early.generation, -42, 6) && !intent.error && intent.pending);
    p.chargeLimitPct = 80;
    assert(!status_reconcile(&intent, latest.generation, &p, 6) && intent.pending);
    assert(status_write_result(&intent, latest.generation, 0, 12) && intent.deadline == 16);
    assert(!status_write_result(&intent, latest.generation, -42, 12) && !intent.error);
    assert(!status_reconcile(&intent, early.generation, &p, 13) && intent.pending);
    assert(!status_reconcile(&intent, latest.generation, &p, 16) && intent.timedOut);
    assert(!intent.pending && !status_reconcile(&intent, latest.generation, &p, 17));
    intent = status_begin_charge(latest, 80, false);
    assert(!status_write_result(&intent, latest.generation, 0, 18) && intent.timedOut);
    intent = status_begin_charge(latest, 80, false);
    assert(status_expire(&intent, 16) && !action_allowed(latest, 16));
    latest = action_begin(&charge, 20);
    intent = status_begin_charge(latest, 80, false);
    assert(status_write_result(&intent, latest.generation, 0, 21));
    p.chargeLimitPct = 75;
    assert(!status_reconcile(&intent, latest.generation, &p, 22) && intent.pending);
    p.chargeLimitPct = 80;
    assert(status_reconcile(&intent, latest.generation, &p, 23) && !intent.pending);
    assert(!status_reconcile(&intent, latest.generation, &p, 24));
    ChargeSetting saved = {80, false, true};
    assert(status_can_restore(saved, true, false, 75, false));
    assert(!status_can_restore(saved, true, false, 80, false));
    assert(!status_can_restore(saved, false, false, 75, false));
    assert(!status_can_restore(saved, true, true, 75, false));
    assert(!status_can_restore((ChargeSetting){0}, true, false, 75, false));
    assert(!status_can_restore((ChargeSetting){0, false, true}, true, false, 100, false));
    assert(status_can_restore((ChargeSetting){75, true, true}, true, false, 75, false));
    p.controlsKnown = false;
    assert(!status_resolve(&p).writable);
    assert(!status_valid_limit(54) && !status_valid_limit(101) && status_valid_limit(55) && status_valid_limit(0));
    assert(status_segment(100, false) == status_segment(0, false));
    assert(status_signed32(0xfffffe0c) == -500 && status_signed32(-500) == -500);
    assert(status_signed32(0) == 0 && status_signed32(65536) == 65536);
    GaugePack a = status_pack(true, 0, 4000, -1000), b = status_pack(true, 0, 3800, 500);
    assert(a.valid && b.valid && a.ma == -1000 && b.ma == 500);
    assert(!status_pack(false, 0, 4000, 50).valid && !status_pack(true, -1, 4000, 50).valid);
    assert(!status_pack(true, 0, 4000, INT64_MAX).valid);
    assert(status_refresh_hz(119875) == 119.875 && !status_refresh_hz(INT64_MAX));
    assert(status_brightness(0, 178, 1952) == 0 && status_brightness(178, 178, 1952) == 0);
    assert(status_brightness(1065, 178, 1952) == 50 && status_brightness(10, 10, 10) == -1);
    assert(status_usb_step(-123) == 0x85 && status_usb_step(0x85) == 0x85);
    assert((status_usb_step(-123) & 0x3f) == 5 && (status_usb_step(-123) & 0x80));
    assert(!status_usb_step(-129) && !status_usb_step(256));
    uint64_t ticks = 0;
    assert(status_tick_delta(UINT32_MAX - 2, 3, &ticks) && ticks == 6);
    assert(!status_tick_delta(5000, 0, &ticks) && ticks == 6);
}

static void test_keyboard_recovery(void) {
    for (int mode = 0; mode <= 1; ++mode) {
        KeyboardPending action = mode ? KeyboardMode : KeyboardVisibility;
        KeyboardRequest request = {0};
        KeyboardState state = {.available = true};
        KeyboardState unrelated = {.available = true, .shown = mode, .automatic = !mode};
        KeyboardState success = {.available = true, .shown = true, .automatic = true};

        assert(keyboard_begin(state, &request.pending, action));
        unsigned first = ++request.generation;
        keyboard_reply(&request, state, state);
        assert(keyboard_current(&request, first)); // query is still due
        keyboard_reply(&request, state, unrelated);
        assert(keyboard_expire(&request, first));
        assert(!request.pending && request.failed == action);
        assert(!keyboard_expire(&request, first));
        keyboard_reply(&request, unrelated, unrelated);
        assert(request.failed == action);
        keyboard_reply(&request, unrelated, success);
        assert(!request.failed); // late success

        assert(keyboard_begin(state, &request.pending, action));
        unsigned second = ++request.generation;
        assert(!keyboard_current(&request, first) && !keyboard_expire(&request, first));
        keyboard_reply(&request, state, success);
        assert(!request.pending && !request.failed);
        assert(!keyboard_current(&request, second) && !keyboard_expire(&request, second));

        assert(keyboard_begin(state, &request.pending, action));
        assert(keyboard_expire(&request, ++request.generation)); // no reply at all
        assert(!request.pending && request.failed == action);
        assert(keyboard_begin(state, &request.pending, action));
        KeyboardState blocked = {.available = true, .blocked = true};
        keyboard_reply(&request, state, blocked);
        assert(!request.pending && !request.failed && !keyboard_can_toggle(blocked));
        keyboard_reply(&request, blocked, state);
        assert(keyboard_begin(state, &request.pending, action));
        keyboard_reply(&request, state, (KeyboardState){0}); // close
        assert(!request.pending && !request.failed);
    }
}

int main(void) {
    test_keyboard_recovery();
    for (unsigned bits = 0; bits < 16; ++bits) {
        KeyboardState state = {bits & 1, bits & 2, bits & 4, bits & 8};
        assert(keyboard_can_toggle(state) == ((bits & 9) == 1));
        KeyboardPending pending = KeyboardIdle;
        assert(keyboard_begin(state, &pending, KeyboardVisibility) == keyboard_can_toggle(state));
        if (!keyboard_can_toggle(state)) continue;
        for (int i = 0; i < 100; ++i) {
            assert(!keyboard_begin(state, &pending, KeyboardVisibility));
            assert(!keyboard_begin(state, &pending, KeyboardMode));
            assert(keyboard_waiting(state, state, pending));
        }
        KeyboardState changed = state;
        changed.shown = !state.shown;
        assert(!keyboard_waiting(state, changed, pending));
        assert(!keyboard_waiting(state, (KeyboardState){0}, pending));
        changed.blocked = true;
        assert(!keyboard_waiting(state, changed, pending));
        pending = KeyboardIdle;
        assert(keyboard_begin(state, &pending, KeyboardMode));
        assert(keyboard_waiting(state, state, pending));
        changed = state;
        changed.automatic = !state.automatic;
        assert(!keyboard_waiting(state, changed, pending));
    }
    assert(piano_storage_gb(0) == 0);
    assert(piano_storage_gb(474500000000ULL) == 474.5);
    assert(piano_storage_gb(1ULL << 30) == 1.073741824);
    test_charge_paths();
    test_bypass_and_freshness();
    test_connection_and_alarms();
    test_manual_inhibition_and_flows();
    test_hold_windows();
    test_pump_provenance();
    test_controls_and_units();
    test_power_sources();
    test_net_rate_computation();
    test_net_rate_formatting();
    test_refresh_interval_clamping();
    test_sparkline_ring_and_helpers();
    test_rt_iflist2_heterogeneous_records();
    test_bar_layer_commit_plan();
    test_popover_debounce();
    puts("format_test: passed");
    return 0;
}
