// SPDX-License-Identifier: GPL-2.0-or-later
// Host tests for the Xiaomi Pad 8 Pro (piano) FS19xx + VA DMIC audio backend and
// board-header parameterization of Sm8750AudioReach / AudioSequence.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "PianoAudioBoard.h"
#include "Sm8750AudioReach.h"
#include "Sm8750Gpr.h"
#include "AudioSequence.h"
#include "PianoPins.h"
#include "Fs19xx.h"
#include "AudioAmps.h"
#include "AudioSha256.h"
#include "AudioSafety.h"
#include "AudioVa.h"

namespace {

unsigned gChecks;
#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);   \
            std::exit(1);                                                           \
        }                                                                           \
        ++gChecks;                                                                  \
    } while (0)

uint32_t le32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint16_t le16(const uint8_t *p) {
    return uint16_t(p[0] | (uint16_t(p[1]) << 8));
}
void put16(uint8_t *p, uint16_t v) {
    p[0] = uint8_t(v & 0xffu);
    p[1] = uint8_t(v >> 8);
}

unsigned walkBlocks(const uint8_t *pkt, uint32_t n, uint32_t *iid, uint32_t *pid, uint32_t *off, uint32_t *sz, unsigned max) {
    GprPacket p{};
    CHECK(gpr_decode(pkt, n, &p) == GprOk && p.size == n && n <= GPR_MAX_PACKET);
    CHECK(p.payload_bytes >= 16 && le32(p.payload + 12) == p.payload_bytes - 16);
    unsigned count = 0;
    for (uint32_t at = 16; at < p.payload_bytes;) {
        CHECK(at + 16 <= p.payload_bytes);
        const uint32_t s = le32(p.payload + at + 8);
        CHECK(at + 16 + s <= p.payload_bytes && le32(p.payload + at + 12) == 0);
        CHECK(count < max);
        iid[count] = le32(p.payload + at);
        pid[count] = le32(p.payload + at + 4);
        off[count] = 24 + at + 16;
        sz[count] = s;
        ++count;
        at += 16 + s;
    }
    return count;
}

void testBoardAndAudioReach() {
    CHECK(PIANO_AUDIO_BACKEND_FS19XX == 1u);
    CHECK(PIANO_AUDIO_CAPTURE_VA_DMIC == 1u);
    CHECK(PIANO_AUDIO_TDM_SLOTS == 4u);
    CHECK(PIANO_AUDIO_SLOT_WIDTH == 32u);
    CHECK(PIANO_AUDIO_SAMPLE_RATE == 48000u);
    CHECK(AR_TDM_BIT_CLOCK == 6144000u);
    CHECK(PIANO_AUDIO_TDM_SYNC_MODE == 1u);
    CHECK(PIANO_AUDIO_TDM_DATA_DELAY == 1u);
    CHECK(PIANO_AUDIO_TDM_EXTRA_CFG == 0u);
    CHECK(PIANO_AUDIO_USE_SPEAKER_MIX == 0u);
    CHECK(PIANO_AUDIO_MIC_LPAIF == 3u);
    CHECK(PIANO_AUDIO_MIC_CODEC_DMA == 1u);
    CHECK(PIANO_AUDIO_MIC_NEED_RX_MCLK == 0u);
    CHECK(PIANO_AUDIO_VA_MACRO == 0x07660000ULL);
    CHECK(PIANO_AUDIO_LPI_TLMM == 0x07760000ULL);
    CHECK(piano_i2c_pins[0] == 64u && piano_i2c_pins[1] == 65u);
    CHECK(piano_tdm_pins[0] == 121u && piano_tdm_pins[1] == 122u && piano_tdm_pins[2] == 123u && piano_tdm_pins[3] == 124u);
    CHECK(piano_amp_reset_gpios[0] == 129u && piano_amp_reset_gpios[1] == 108u &&
          piano_amp_reset_gpios[2] == 128u && piano_amp_reset_gpios[3] == 107u);
    CHECK(piano_amp_addresses[0] == 0x35u && piano_amp_addresses[1] == 0x37u &&
          piano_amp_addresses[2] == 0x34u && piano_amp_addresses[3] == 0x36u);

    ArTdm tdm{};
    ar_sm8750_tdm(&tdm);
    CHECK(tdm.lpaif_type == 0 && tdm.intf_idx == 1 && tdm.sync_src == 1 && tdm.data_out_enable == 1);
    CHECK(tdm.slot_mask == 0x0fu && tdm.slots == 4u && tdm.slot_width == 32u);
    CHECK(tdm.sync_mode == 1u && tdm.invert_sync == 0u && tdm.data_delay == 1u);

    uint8_t buf[GPR_MAX_PACKET];
    uint32_t iid[8], pid[8], off[8], sz[8];
    const ArFormat slots4 = {48000, 32, 4};
    uint32_t n = ar_config_speaker_tdm(buf, sizeof buf, AR_PORT_APM, 1, &tdm, &slots4);
    CHECK(n > 0 && walkBlocks(buf, n, iid, pid, off, sz, 8) == 3u);
    CHECK(pid[0] == 0x0800101Bu && pid[1] == 0x08001017u && pid[2] == 0x08001018u);
    CHECK(le32(buf + off[0] + 12) == 0x0fu && le16(buf + off[0] + 16) == 4u &&
          le16(buf + off[0] + 20) == 1u && le16(buf + off[0] + 24) == 1u);

    // Piano 4-channel speaker MFC has no piano 4->8 CHMIXER block.
    n = ar_config_speaker_mfc(buf, sizeof buf, AR_PORT_APM, 2, &slots4);
    CHECK(n > 0 && walkBlocks(buf, n, iid, pid, off, sz, 8) == 1u);
    CHECK(iid[0] == AR_IID_SPK_MFC && pid[0] == 0x08001024u);
    CHECK(le32(buf + off[0]) == 48000u && le16(buf + off[0] + 4) == 32u && le16(buf + off[0] + 6) == 4u);
    CHECK(le16(buf + off[0] + 8) == AR_CH_FL && le16(buf + off[0] + 10) == AR_CH_FR &&
          le16(buf + off[0] + 12) == AR_CH_LS && le16(buf + off[0] + 14) == AR_CH_RS);

    // Piano mic uses VA TX0 codec DMA (LPAIF_VA=3, CODEC_TX0=1) and 3 PRM clock steps (no RX mclk 0x312).
    const ArFormat mic2 = {48000, 16, 2};
    n = ar_config_mic_device(buf, sizeof buf, AR_PORT_APM, 3, &mic2, 0x3u);
    CHECK(n > 0 && walkBlocks(buf, n, iid, pid, off, sz, 8) == 4u);
    CHECK(pid[2] == 0x08001063u && le32(buf + off[2]) == 3u && le32(buf + off[2] + 4) == 1u && le32(buf + off[2] + 8) == 3u);

    unsigned clockSteps = 0;
    const ArStep *clocks = ar_capture_clock_steps(&clockSteps);
    CHECK(clocks != nullptr && clockSteps == 3u);

    // Speaker plan defaults request 6.144 MHz bit clock and 4 TDM slots.
    ArSpeakerPlan plan{};
    ar_speaker_defaults(&plan);
    CHECK(plan.slots.channels == 4u && plan.tdm.slots == 4u && plan.tdm.sync_mode == 1u && plan.tdm.data_delay == 1u);
    unsigned spkSteps = 0;
    const ArStep *steps = ar_speaker_steps(&spkSteps);
    ArSeq seq{};
    ar_seq_init(&seq, steps, spkSteps, AR_PORT_APM, AR_PORT_PRM, 0x100, &plan);
    n = ar_seq_next(&seq, buf, sizeof buf);
    GprPacket p{};
    CHECK(n > 0 && gpr_decode(buf, n, &p) == GprOk && p.opcode == AR_OP_PRM_REQUEST);
    CHECK(le32(p.payload + 36) == AR_CLK_SEC_TDM_IBIT && le32(p.payload + 40) == 6144000u);
}

void testPins() {
    using namespace pianoaudio;
    CHECK(!foreign(0x00000000u));
    CHECK(foreign(kCtlEgpioPresent));
    CHECK(!foreign(kCtlEgpioPresent | kCtlEgpioEnable));

    const uint32_t tdm = tdmCtl(0x00001003u);
    CHECK((tdm & kCtlFunction) == (1u << 2));
    CHECK((tdm & kCtlDrive) == (3u << 6));
    CHECK((tdm & kCtlPull) == 0u && (tdm & kCtlOe) == 0u);
    CHECK((tdm & kCtlEgpioEnable) == kCtlEgpioEnable);

    // Regular reset pin (gpio128/129): OE set, function 0, eGPIO untouched.
    const uint32_t rstRegular = resetCtl(0x0000001cu);
    CHECK((rstRegular & kCtlFunction) == 0u && (rstRegular & kCtlOe) == kCtlOe && (rstRegular & kCtlEgpioEnable) == 0u);
    // eGPIO-capable reset pin (gpio107/108): claims main TLMM by setting eGPIO enable bit 12.
    const uint32_t rstEgpio = resetCtl(kCtlEgpioPresent | 0x1cu);
    CHECK((rstEgpio & kCtlOe) == kCtlOe && (rstEgpio & kCtlEgpioEnable) == kCtlEgpioEnable);
    CHECK(resetIo(false) == 0u && resetIo(true) == kIoOut);

    const uint32_t low = i2cCtl(0x00000004u, true);
    const uint32_t high = i2cCtl(0x00000004u, false);
    CHECK((low & kCtlPull) == kCtlPullUp && (low & kCtlFunction) == 0u && (low & kCtlOe) == kCtlOe);
    CHECK((high & kCtlPull) == kCtlPullUp && (high & kCtlFunction) == 0u && (high & kCtlOe) == 0u);

    // TLMM CTL from a cleared pin: strong I2C pull and normal bias, with OE only when low.
    CHECK(i2cCtl(0, false) == 0x2003u);
    CHECK(i2cCtl(0, true) == 0x2203u);
    const uint32_t saved = 0x2000u | kCtlDrive;
    CHECK(i2cCtl(saved | kCtlOe, false) == (kCtlDrive | 0x2003u));
    CHECK(i2cCtl(saved, true) == (kCtlDrive | 0x2203u));
}

// Build a valid synthetic fs19xx.fsm container with blocks for all 4 piano addresses.
uint32_t buildSyntheticFsm(uint8_t *out, uint32_t cap) {
    static const uint8_t kAddrs[4] = {0x35u, 0x37u, 0x34u, 0x36u};
    std::memset(out, 0, cap);
    const uint32_t descCount = 4;
    const uint32_t headerBytes = 28 + 4 * descCount;
    uint32_t cursor = headerBytes;
    put16(out + 26, uint16_t(descCount));

    for (uint32_t i = 0; i < descCount; ++i) {
        const uint32_t blockOff = cursor;
        put16(out + 28 + 4 * i, uint16_t(blockOff));
        put16(out + 28 + 4 * i + 2, 0u);  // FSM_DESC_BLOCK

        uint8_t *blk = out + blockOff;
        put16(blk + 0, 0x8001u);            // valid version
        put16(blk + 26, 3u);                // 3 lists: speaker, common, scenes
        put16(blk + 30, kAddrs[i]);         // I2C address
        put16(blk + 32, 0x2900u);           // FS19xx family 0x29

        const uint32_t listDirBytes = 3 * 4;
        const uint32_t spkRel = listDirBytes;              // count(2) + 2 words(4) = 6
        const uint32_t comRel = spkRel + 6;                // count(2) + 3 units(12) = 14
        const uint32_t scnRel = comRel + 14;               // count(2) + 1 unit(6) = 8
        put16(blk + 40 + 0, uint16_t(spkRel)); put16(blk + 40 + 2, 1u);
        put16(blk + 40 + 4, uint16_t(comRel)); put16(blk + 40 + 6, 2u);
        put16(blk + 40 + 8, uint16_t(scnRel)); put16(blk + 40 + 10, 3u);

        uint8_t *spk = blk + 40 + spkRel;
        put16(spk + 0, 2u); put16(spk + 2, 0u); put16(spk + 4, 0x0123u);

        // Common units intentionally try to clear PWDN, unmute DAC, and set gain 0xff
        // to prove fs19xx_filter forces PWDN=1, mute=1, and gain<=231 during configure.
        uint8_t *com = blk + 40 + comRel;
        put16(com + 0, 3u);
        put16(com + 2, 0xf000u | FS19XX_REG_PWRCTRL); put16(com + 4, 0x0000u);
        put16(com + 6, 0xf000u | FS19XX_REG_DACCTRL); put16(com + 8, FS19XX_DACCTRL_UNMUTE);
        put16(com + 10, 0xf000u | FS19XX_REG_VOLCTRL); put16(com + 12, 0xffc0u);

        uint8_t *scn = blk + 40 + scnRel;
        put16(scn + 0, 1u);
        put16(scn + 2, FSM_SCENE_MUSIC);
        put16(scn + 4, 0xf000u | FS19XX_REG_I2SCTRL);
        put16(scn + 6, 0x9800u);

        cursor = blockOff + 40 + scnRel + 8;
    }

    CHECK(cursor <= cap);
    put16(out + 22, uint16_t(cursor));
    put16(out + 24, fsm_crc16(out + 26, cursor - 26));
    return cursor;
}

struct MockAmp {
    uint16_t regs[256];
    bool present;
    bool nack;
    bool resetReleased;
};

struct MockBus {
    MockAmp amps[4];
    unsigned doneCalls;
    bool failOnAddr36;
};

int mockSlot(uint8_t addr) {
    switch (addr) {
    case 0x35u: return 0;
    case 0x37u: return 1;
    case 0x34u: return 2;
    case 0x36u: return 3;
    default: return -1;
    }
}

int mockTransfer(void *ctx, uint8_t addr, const uint8_t *out, uint32_t outLen, uint8_t *in, uint32_t inLen) {
    auto *bus = static_cast<MockBus *>(ctx);
    const int s = mockSlot(addr);
    if (s < 0) return -1;
    MockAmp &a = bus->amps[s];
    if (!a.present || !a.resetReleased || a.nack || (bus->failOnAddr36 && addr == 0x36u)) return -1;
    if (inLen == 0) {
        if (outLen != 3) return -1;
        const uint8_t reg = out[0];
        const uint16_t val = uint16_t((uint16_t(out[1]) << 8) | out[2]);
        a.regs[reg] = val;
        if (reg == FS19XX_REG_PWRCTRL && val == FS19XX_PWRCTRL_I2CR) {
            a.regs[FS19XX_REG_CHIPINI] = 0x0003u;
            return -1;  // soft reset is unacked on hardware
        }
        if (reg == FS19XX_REG_PWRCTRL) {
            if (val & FS19XX_PWRCTRL_PWDN) a.regs[FS19XX_REG_DIGSTAT] &= ~FS19XX_DIGSTAT_DACRUN;
            else a.regs[FS19XX_REG_DIGSTAT] |= FS19XX_DIGSTAT_DACRUN;
        }
        return 0;
    }
    if (outLen != 1 || inLen != 2) return -1;
    const uint16_t val = a.regs[out[0]];
    in[0] = uint8_t(val >> 8);
    in[1] = uint8_t(val & 0xffu);
    return 0;
}

void mockSleep(void *, uint32_t) {}

int mockReset(void *owner, unsigned slot, int release) {
    auto *bus = static_cast<MockBus *>(owner);
    if (slot >= 4) return -1;
    bus->amps[slot].resetReleased = release != 0;
    return 0;
}

void mockDone(void *owner) {
    static_cast<MockBus *>(owner)->doneCalls++;
}

void testFs19xxAndGroup() {
    // Safety filter invariants.
    int changed = 0;
    CHECK(fs19xx_filter(FS19XX_REG_PWRCTRL, 0x0000u, &changed) == FS19XX_PWRCTRL_PWDN && changed == 1);
    CHECK(fs19xx_filter(FS19XX_REG_DACCTRL, FS19XX_DACCTRL_UNMUTE, &changed) == FS19XX_DACCTRL_MUTE && changed == 1);
    CHECK(fs19xx_filter(FS19XX_REG_VOLCTRL, 0xffc0u, &changed) == ((FS19XX_GAIN_CAP << 8) | 0xc0u) && changed == 1);
    CHECK(fs19xx_gain_clamp(255u) == FS19XX_GAIN_HARD_LIMIT);
    CHECK(FS19XX_GAIN_CAP == 231u && FS19XX_GAIN_HARD_LIMIT == 243u);

    uint8_t fsm[1024];
    const uint32_t fsmSize = buildSyntheticFsm(fsm, sizeof fsm);
    uint32_t desc = 0;
    CHECK(fsm_check(fsm, fsmSize, &desc) == FsmOk && desc == 4u);
    // Corrupt CRC must fail.
    fsm[fsmSize - 1] ^= 0x55u;
    CHECK(fsm_check(fsm, fsmSize, nullptr) == FsmBadCrc);
    fsm[fsmSize - 1] ^= 0x55u;

    MockBus bus{};
    for (auto &a : bus.amps) {
        a.present = true;
        a.regs[FS19XX_REG_DEVID] = FS19XX_DEVID;
        a.regs[FS19XX_REG_REVID] = 0x0001u;
        a.regs[FS19XX_REG_STATUS] = 0x0042u;
    }
    const Fs19xxBus fsBus = {&bus, mockTransfer, mockSleep};
    const AudioAmpsIo io = {&bus, &fsBus, mockReset, mockDone};
    AudioAmps amps{};
    audio_amps_init(&amps, &io);

    CHECK(audio_amps_probe(&amps) == 0x0fu);
    CHECK(bus.doneCalls > 0);
    // Stock-only check rejects synthetic container (any=0) and holds all 4 in reset!
    CHECK(audio_amps_configure(&amps, fsm, fsmSize, 0) == AudioAmpsErrPreset);
    for (const auto &a : bus.amps) CHECK(!a.resetReleased);

    // Re-probe and configure with any=1 to verify filter + bring-up + status check + shutdown.
    CHECK(audio_amps_probe(&amps) == 0x0fu);
    CHECK(audio_amps_configure(&amps, fsm, fsmSize, 1) == AudioAmpsOk);
    for (unsigned s = 0; s < 4; ++s) {
        CHECK(amps.amp[s].filtered >= 3u);
        CHECK((bus.amps[s].regs[FS19XX_REG_PWRCTRL] & FS19XX_PWRCTRL_PWDN) != 0);
        CHECK((bus.amps[s].regs[FS19XX_REG_VOLCTRL] >> 8) <= FS19XX_GAIN_CAP);
    }

    // Start at capped passthrough gain (231 = -9 dB), unmute, check status, then shut down.
    CHECK(audio_amps_start_capped(&amps, 255u, FS19XX_GAIN_CAP) == AudioAmpsOk);
    for (unsigned s = 0; s < 4; ++s) {
        CHECK((bus.amps[s].regs[FS19XX_REG_VOLCTRL] >> 8) == FS19XX_GAIN_CAP);
        CHECK(bus.amps[s].regs[FS19XX_REG_PLLCTRL1] == FS19XX_PLL1_6M144);
        CHECK(bus.amps[s].regs[FS19XX_REG_PLLCTRL2] == FS19XX_PLL2_6M144);
        CHECK(bus.amps[s].regs[FS19XX_REG_PLLCTRL3] == FS19XX_PLL3_6M144);
        CHECK(bus.amps[s].regs[FS19XX_REG_OTPACC] == 0u);
        CHECK(bus.amps[s].regs[FS19XX_REG_DACCTRL] == FS19XX_DACCTRL_MUTE);
    }
    CHECK(audio_amps_unmute(&amps) == AudioAmpsOk);
    CHECK(audio_amps_read(&amps) == 0u);
    CHECK(audio_amps_check(&amps) == 0u);
    // Divergent STATUS on one amp is caught by audio_amps_check.
    bus.amps[2].regs[FS19XX_REG_STATUS] ^= 0x0001u;
    CHECK(audio_amps_read(&amps) == 0u);
    CHECK(audio_amps_check(&amps) != 0u);
    CHECK(audio_amps_off(&amps) == 0u);
    for (unsigned s = 0; s < 4; ++s) {
        CHECK((bus.amps[s].regs[FS19XX_REG_PWRCTRL] & FS19XX_PWRCTRL_PWDN) != 0);
        CHECK(bus.amps[s].regs[FS19XX_REG_SYSCTRL] == 0u);
    }

    // Shutdown bus error forces hardware reset on all four.
    CHECK(audio_amps_start_capped(&amps, FS19XX_GAIN_CAP, FS19XX_GAIN_CAP) == AudioAmpsOk);
    bus.failOnAddr36 = true;
    CHECK(audio_amps_off(&amps) == (1u << 3));
    for (const auto &a : bus.amps) CHECK(!a.resetReleased);
}

void testSafetyChain() {
    AudioChain chain{};
    CHECK(audio_chain_init(&chain, 4u) == 0);
    CHECK(audio_chain_set_ceiling(&chain, 32767) == AUDIO_CEILING_MAX);
    CHECK(audio_chain_set_gain(&chain, AUDIO_Q15_ONE) == AUDIO_Q15_ONE);

    // Feed 30 ms of full-scale alternating signal -> fade-in completes at 20 ms and peak is clamped <= AUDIO_CEILING_MAX.
    int16_t quad[480 * 4];
    for (int period = 0; period < 3; ++period) {
        for (int i = 0; i < 480; ++i) {
            const int16_t s = (i & 1) ? 32767 : -32767;
            quad[4 * i + 0] = s;
            quad[4 * i + 1] = s;
            quad[4 * i + 2] = s;
            quad[4 * i + 3] = s;
        }
        audio_chain_run(&chain, quad, 480);
        for (int i = 0; i < 480 * 4; ++i) {
            CHECK(quad[i] <= AUDIO_CEILING_MAX && quad[i] >= -AUDIO_CEILING_MAX);
        }
    }
    CHECK(chain.clamped > 0);
}

struct MockVa {
    uint32_t vaRegs[0x1000 / 4];
    uint32_t pinRegs[4][2];
};

uint32_t mockVaRead(void *ctx, uint32_t off) {
    return static_cast<MockVa *>(ctx)->vaRegs[off / 4];
}
void mockVaWrite(void *ctx, uint32_t off, uint32_t v) {
    static_cast<MockVa *>(ctx)->vaRegs[off / 4] = v;
}
uint32_t mockPinRead(void *ctx, unsigned pin, unsigned off) {
    return static_cast<MockVa *>(ctx)->pinRegs[pin][off / 4];
}
void mockPinWrite(void *ctx, unsigned pin, unsigned off, uint32_t v) {
    static_cast<MockVa *>(ctx)->pinRegs[pin][off / 4] = v;
}

void testVaCapture() {
    AudioVaPin pins[AUDIO_VA_PINS]{};
    const unsigned count = audio_va_pins(PIANO_AUDIO_MIC_ROUTE, pins);
    CHECK(count == 4u);
    CHECK(pins[0].gpio == 6u && pins[0].cfg == 0x244u && pins[0].drive == 1);
    CHECK(pins[1].gpio == 7u && pins[1].cfg == 0x044u && pins[1].drive == 0);
    CHECK(pins[2].gpio == 8u && pins[2].cfg == 0x244u && pins[2].drive == 1);
    CHECK(pins[3].gpio == 9u && pins[3].cfg == 0x044u && pins[3].drive == 0);

    MockVa hw{};
    for (unsigned i = 0; i < 4; ++i) {
        hw.pinRegs[i][0] = 0x100u + i;
        hw.pinRegs[i][1] = 0u;
    }
    hw.vaRegs[VA_DMIC_CFG / 4] = 0x80u;
    const AudioVaPinIo pinIo = {&hw, mockPinRead, mockPinWrite};
    const AudioVaIo vaIo = {&hw, mockVaRead, mockVaWrite, mockSleep};
    AudioVaPinState states[AUDIO_VA_PINS]{};

    CHECK(audio_va_pin_apply(&pinIo, pins, states, count) == 0u);
    AudioVaReadback rb{};
    CHECK(audio_va_on(&vaIo, PIANO_AUDIO_VA_GAIN, PIANO_AUDIO_MIC_ROUTE, &rb) == 0);
    CHECK((rb.mclk & 1u) == 1u && (rb.mux[0] & 0xf0u) == 0x10u && (rb.mux[1] & 0xf0u) == 0x30u);
    CHECK(hw.vaRegs[VA_TX_VOL(0) / 4] == uint32_t(uint8_t(124 - 84)));
    CHECK(hw.vaRegs[VA_TX_VOL(1) / 4] == uint32_t(uint8_t(124 - 84)));

    CHECK(audio_va_off(&vaIo, PIANO_AUDIO_MIC_ROUTE, &rb) == 0);
    CHECK((hw.vaRegs[VA_MCLK_CONTROL / 4] & 1u) == 0u);
    CHECK(audio_va_pin_restore(&pinIo, states, count) == 0u);
    for (unsigned i = 0; i < 4; ++i) CHECK(hw.pinRegs[i][0] == 0x100u + i);

    // HPF startup cutoff restore (Project-SunUEFI 0772):
    // 1. After settling, audio_va_hpf_restore restores the saved cutoff per decimator.
    hw = {};
    hw.vaRegs[VA_DMIC_CFG / 4] = 0x80u;
    hw.vaRegs[VA_TX_CFG0(0) / 4] = 1u << 5;   // e.g. 75 Hz prior cutoff
    hw.vaRegs[VA_TX_CFG0(1) / 4] = 2u << 5;   // already 150 Hz: no restore pending
    AudioVaHpf hpf{};
    CHECK(audio_va_on_hpf(&vaIo, PIANO_AUDIO_VA_GAIN, PIANO_AUDIO_MIC_ROUTE, &rb, &hpf) == 0);
    CHECK(((hw.vaRegs[VA_TX_CFG0(0) / 4] >> 5) & 3u) == VA_HPF_150HZ);
    CHECK(hpf.pending[0] == 1u && hpf.cutoff[0] == (1u << 5));
    CHECK(hpf.pending[1] == 0u);
    audio_va_hpf_restore(&vaIo, &hpf);
    CHECK(((hw.vaRegs[VA_TX_CFG0(0) / 4] >> 5) & 3u) == 1u && hpf.pending[0] == 0u);
    CHECK(audio_va_off_hpf(&vaIo, PIANO_AUDIO_MIC_ROUTE, &rb, &hpf) == 0);

    // 2. On short recordings, audio_va_off_hpf restores the saved cutoff while muted before clock off.
    hw = {};
    hw.vaRegs[VA_DMIC_CFG / 4] = 0x80u;
    hw.vaRegs[VA_TX_CFG0(0) / 4] = 0u;        // 4 Hz default cutoff
    hw.vaRegs[VA_TX_CFG0(1) / 4] = 3u << 5;   // saved non-150 Hz cutoff
    hpf = {};
    CHECK(audio_va_on_hpf(&vaIo, PIANO_AUDIO_VA_GAIN, PIANO_AUDIO_MIC_ROUTE, &rb, &hpf) == 0);
    CHECK(hpf.pending[0] == 1u && hpf.pending[1] == 1u);
    CHECK(audio_va_off_hpf(&vaIo, PIANO_AUDIO_MIC_ROUTE, &rb, &hpf) == 0);
    CHECK(((hw.vaRegs[VA_TX_CFG0(0) / 4] >> 5) & 3u) == 0u && hpf.pending[0] == 0u);
    CHECK(((hw.vaRegs[VA_TX_CFG0(1) / 4] >> 5) & 3u) == 3u && hpf.pending[1] == 0u);
}

void testRealStockPresetIfPresent(const char *path) {
    if (!path || !path[0]) return;
    FILE *fp = std::fopen(path, "rb");
    if (!fp) return;
    uint8_t buf[AUDIO_PRESET_MAX_BYTES];
    const size_t n = std::fread(buf, 1, sizeof buf, fp);
    std::fclose(fp);
    CHECK(n == AUDIO_PRESET_BYTES);
    CHECK(audio_preset_is_stock(buf, uint32_t(n)) == 1);
    int fsmErr = -1, stock = 0;
    CHECK(audio_preset_check(buf, uint32_t(n), 0, &fsmErr, &stock) == AudioPresetOk);
    CHECK(fsmErr == FsmOk && stock == 1);
    static const uint8_t kAddrs[4] = {0x35u, 0x37u, 0x34u, 0x36u};
    for (uint8_t addr : kAddrs) {
        Fs19xxPreset preset{};
        CHECK(fsm_find(buf, uint32_t(n), addr, FS19XX_DEVID, &preset) == FsmOk);
        CHECK(preset.common_count > 0 && preset.scene_count > 0);
    }
}

}  // namespace

int main(int argc, char **argv) {
    testBoardAndAudioReach();
    testPins();
    testFs19xxAndGroup();
    testSafetyChain();
    testVaCapture();
    if (argc > 1) testRealStockPresetIfPresent(argv[1]);
    std::printf("PASS piano_audio_host: %u checks\n", gChecks);
    return 0;
}
