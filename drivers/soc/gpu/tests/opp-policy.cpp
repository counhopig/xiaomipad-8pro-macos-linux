// SPDX-License-Identifier: BSD-2-Clause-Patent
// Uses the pinned upstream A830PowerFakes.h register/scheduler model.
#include "A830PowerFakes.h"
#include "Sm8750GpuInputs.h"
#include "A830Idle.h"
#include "A830Suspend.h"
#include "Adreno830OppMax.h"
#include "../../thermal/ThermalEnvelope.h"

static const Adreno830Level bins[][16] = {SM8750_GPU_BIN0_LEVELS, SM8750_GPU_BIN1_LEVELS,
    SM8750_GPU_BIN2_LEVELS, SM8750_GPU_BIN3_LEVELS, SM8750_GPU_BIN4_LEVELS, SM8750_GPU_BIN5_LEVELS};
static const unsigned counts[] = {SM8750_GPU_BIN0_COUNT, SM8750_GPU_BIN1_COUNT, SM8750_GPU_BIN2_COUNT,
    SM8750_GPU_BIN3_COUNT, SM8750_GPU_BIN4_COUNT, SM8750_GPU_BIN5_COUNT};
static uint32_t temperature = 450;
static uint32_t tsens(void *, uint32_t) { return temperature | (1u << 21); }

static void initBin2(A830PowerState &power, A830Recovery &recovery, A830Dcvs &dcvs, A830DcvsConfig c)
{
    resetAll();
    gQueuePower=&power;
    CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(c.initialLevel,c.initialBus);
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    temperature=450;
    CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
    CHECK(dcvs.start()==kIOReturnSuccess);
}

static void testDeadlineBoost()
{
    constexpr uint64_t Ms=1000000ull;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=2;c.initialBus=2;c.wakeBoostKhz=0;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==2 && dcvs.bus()==2);

    // 1. Fence retires before deadline - 3 ms: no boost.
    gOps.lastSubmitted=10;gOps.retired=9;
    dcvs.noteSubmit();
    dcvs.noteFenceDeadline(10,gEnv.now+8*Ms);
    uint64_t next=dcvs.serviceTick(gEnv.now);
    CHECK(next==gEnv.now+5*Ms);
    CHECK(dcvs.level()==2 && dcvs.stats().deadlineBoosts==0);
    gOps.retired=10;
    gEnv.now+=5*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==2 && dcvs.bus()==2 && dcvs.stats().deadlineBoosts==0);

    // 2. Fence still unretired at deadline - 3 ms: clock doubles (222 -> 525 MHz, level 6) and bus rises to bus_max (6).
    gOps.lastSubmitted=11;gOps.retired=10;
    dcvs.noteSubmit();
    const uint64_t startNs=gEnv.now;
    dcvs.noteFenceDeadline(11,startNs+8*Ms);
    next=dcvs.serviceTick(gEnv.now);
    CHECK(next==startNs+5*Ms);
    CHECK(dcvs.level()==2);
    gEnv.now=startNs+5*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1);
    CHECK(dcvs.level()==6 && dcvs.khz(dcvs.level())==525000);
    CHECK(dcvs.bus()==bins[2][5].bus_max && dcvs.bus()==6);
    CHECK(dcvs.bus()>bins[2][5].bus);

    // 3. Consecutive missed deadline while boosted doubles again (525 -> 1050 MHz, level 13, bus_max 11), then clamps at ceiling (1100 MHz).
    gOps.lastSubmitted=12;gOps.retired=11;
    dcvs.noteSubmit();
    dcvs.noteFenceDeadline(12,gEnv.now+2*Ms);   // already within 3 ms lead -> immediate trigger
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==2);
    CHECK(dcvs.level()==13 && dcvs.khz(dcvs.level())==1050000 && dcvs.bus()==11);
    gOps.lastSubmitted=13;gOps.retired=12;
    dcvs.noteFenceDeadline(13,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==14 && dcvs.khz(dcvs.level())==1100000 && dcvs.bus()==11);

    // 4. After 50 ms hold, boost hands back to normal DCVS (both clock and bus return to policy/busOf).
    gOps.retired=13;
    gEnv.now+=50*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(!dcvs.deadlineBoostActive(gEnv.now));
    CHECK(dcvs.level()==dcvs.policyLevel() && dcvs.bus()==dcvs.busOf(dcvs.level()));

    // 5. Pipelined two fences: earlier retires before trigger, later still fires at its own trigger.
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);
    gOps.lastSubmitted=21;gOps.retired=19;
    dcvs.noteSubmit();
    const uint64_t t0=gEnv.now;
    dcvs.noteFenceDeadline(20,t0+7*Ms);   // trigger t0+4 ms
    dcvs.noteFenceDeadline(21,t0+15*Ms);  // trigger t0+12 ms
    next=dcvs.serviceTick(t0);
    CHECK(next==t0+4*Ms);
    gOps.retired=20;
    gEnv.now=t0+4*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==0 && dcvs.level()==2 && next==t0+12*Ms);
    gEnv.now=t0+12*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1 && dcvs.level()==6 && dcvs.bus()==6);

    // 6. 32-bit wrap-around fence comparison.
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);
    gOps.lastSubmitted=0xffffffffu;gOps.retired=0xfffffffeu;
    dcvs.noteFenceDeadline(0xffffffffu,gEnv.now+2*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1 && dcvs.level()==6);
    gOps.retired=0u;
    gEnv.now+=50*Ms;
    dcvs.serviceTick(gEnv.now);
    dcvs.noteFenceDeadline(0xffffffffu,gEnv.now+1*Ms);  // already retired across wrap
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1);

    // 7. Runtime toggle (machdep.sm8750_gpu_deadline_boost): 0 cancels active boost at once and blocks new deadlines.
    gOps.lastSubmitted=2;gOps.retired=1;
    dcvs.noteFenceDeadline(2,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.deadlineBoostActive(gEnv.now) && dcvs.level()==6 && dcvs.bus()==6);
    CHECK(adreno830_dcvs_deadline_boost_enabled()==1);
    adreno830_dcvs_set_deadline_boost(0);
    CHECK(adreno830_dcvs_deadline_boost_enabled()==0);
    dcvs.serviceTick(gEnv.now);
    CHECK(!dcvs.deadlineBoostActive(gEnv.now) && dcvs.level()==dcvs.policyLevel() && dcvs.bus()==dcvs.busOf(dcvs.level()));
    const uint32_t boostsBefore=dcvs.stats().deadlineBoosts;
    adreno830_dcvs_fence_deadline(2,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==boostsBefore && !dcvs.deadlineBoostActive(gEnv.now));
    adreno830_dcvs_set_deadline_boost(1);
    CHECK(adreno830_dcvs_deadline_boost_enabled()==1);

    // 8. The external ceiling (the thermal control's) still caps the deadline boost.
    adreno830_dcvs_set_ceiling(160000);
    gEnv.now+=16*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.ceiling()==1 && dcvs.level()==1);
    gOps.lastSubmitted=3;gOps.retired=2;
    dcvs.noteFenceDeadline(3,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1);
    adreno830_dcvs_set_ceiling(0);

    // 9. Transient non-input wakeBoost (734 MHz / 80 ms) must not ratchet on the first missed deadline
    //    even while wakeBoost is already active (level_ == 734 MHz): doubles policy floor 160 -> 342 MHz
    //    rather than doubling active wakeBoost 734 -> 1100 MHz, while consecutive misses still escalate.
    A830DcvsConfig wc;
    wc.acd=true;wc.sustainKhz=0;wc.initialLevel=1;wc.initialBus=2;
    wc.wakeBoostKhz=734000;wc.wakeBoostMs=80;wc.touchBoostKhz=734000;wc.touchHoldMs=300;
    initBin2(power,recovery,dcvs,wc);
    for(unsigned i=0;i<10;++i) {
        gEnv.now+=16*Ms;
        dcvs.serviceTick(gEnv.now);
    }
    CHECK(dcvs.level()==1 && dcvs.policyLevel()==1);
    // Establish active wakeBoost FIRST (steer() sets wakeUntil_ and votes 734 MHz), then trigger a deadline
    // inside the 80 ms wakeBoost window so pre-fix max8(level_, wanted(now)) would ratchet 734 -> 1100 MHz.
    gOps.lastSubmitted=40;gOps.retired=39;
    dcvs.noteSubmit();
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().wakeBoosts==1 && dcvs.khz(dcvs.level())==734000);
    gEnv.now+=5*Ms;
    dcvs.noteFenceDeadline(40,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1);
    CHECK(dcvs.khz(dcvs.level())==734000);   // 2x floor (160 -> 342 MHz), not ratcheted above wakeBoost
    gOps.lastSubmitted=41;gOps.retired=40;
    dcvs.noteFenceDeadline(41,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==2 && dcvs.khz(dcvs.level())==734000);   // 2x 342 -> 734 MHz
    gOps.lastSubmitted=42;gOps.retired=41;
    dcvs.noteFenceDeadline(42,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==3 && dcvs.khz(dcvs.level())==1100000);  // third consecutive miss escalates

    // 10. Interactive touchBoost (734 MHz) and explicit requestBoost (734 MHz) MUST remain in baseLevel
    //     so the first missed frame escalates immediately to ceiling (1100 MHz).
    initBin2(power,recovery,dcvs,wc);
    for(unsigned i=0;i<10;++i) {
        gEnv.now+=16*Ms;
        dcvs.serviceTick(gEnv.now);
    }
    CHECK(dcvs.level()==1 && dcvs.policyLevel()==1);
    sm8750_gpu_input_boost();
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==734000);
    gOps.lastSubmitted=50;gOps.retired=49;
    dcvs.noteFenceDeadline(50,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1 && dcvs.khz(dcvs.level())==1100000);

    initBin2(power,recovery,dcvs,wc);
    for(unsigned i=0;i<10;++i) {
        gEnv.now+=16*Ms;
        dcvs.serviceTick(gEnv.now);
    }
    dcvs.requestBoost(734000,300);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==734000);
    gOps.lastSubmitted=60;gOps.retired=59;
    dcvs.noteFenceDeadline(60,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==1 && dcvs.khz(dcvs.level())==1100000);
}

static void testIdleExitWindow()
{
    constexpr uint64_t Ms=1000000ull;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;c.wakeBoostKhz=0;
    c.idleWindowMs=250;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    initBin2(power,recovery,dcvs,c);
    // Enter idle at the floor.
    for(unsigned i=0;i<10;++i) {
        gEnv.now+=16*Ms;
        dcvs.serviceTick(gEnv.now);
    }
    CHECK(dcvs.isIdle() && dcvs.level()==1);
    const uint32_t winBefore=dcvs.stats().windows;
    // Stay idle for 100 ms (< 250 ms idleWindowMs), then submit a frame.
    gEnv.now+=100*Ms;
    gOps.lastSubmitted=1;gOps.retired=0;
    dcvs.noteSubmit();
    const uint64_t next=dcvs.serviceTick(gEnv.now);
    // Stretched idle window must close immediately at submit time, leaving a full 16 ms next window (no 1 ms catch-up).
    CHECK(!dcvs.isIdle());
    CHECK(dcvs.stats().windows==winBefore+1);
    CHECK(next==gEnv.now+16*Ms);
    // Next 16 ms of saturated GPU work must not be diluted by the prior 100 ms idle span and must ramp up immediately.
    gEnv.now+=16*Ms;
    gHw.busyTicks+=uint64_t(A830_XO_HZ)*15/1000;
    gOps.retired=1;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()>1);
}

static void testHangcheckAlignment()
{
    constexpr uint64_t Ms=1000000ull;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=2;c.initialBus=2;c.wakeBoostKhz=0;
    initBin2(power,recovery,dcvs,c);
    CHECK(recovery.config().watchdogPeriodMs==250);
    CHECK(recovery.config().watchdogLimitMs==500);

    // 1. Stuck CP without progress fires at 500 ms after first arming (strictly < display 2000 ms).
    gOps.lastSubmitted=10;gOps.retired=9;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=100;
    gPipeRegs[A8XX_CP_IB1_BASE]=0x1000;
    gPipeRegs[A8XX_CP_IB1_REM_SIZE]=16;
    CHECK(!recovery.watchdogTick(gEnv.now));
    gEnv.now+=250*Ms;
    CHECK(!recovery.watchdogTick(gEnv.now));
    gEnv.now+=250*Ms;
    CHECK(recovery.watchdogTick(gEnv.now));
    CHECK(recovery.pending() && recovery.stats().reports==1);

    // 2. Advancing CP without fence retirement allows at most 3 progress retries, then declares hang.
    initBin2(power,recovery,dcvs,c);
    gOps.lastSubmitted=20;gOps.retired=19;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=200;
    CHECK(!recovery.watchdogTick(gEnv.now));
    for(unsigned retry=0;retry<3;++retry) {
        gEnv.now+=250*Ms;
        gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=201+retry;
        CHECK(!recovery.watchdogTick(gEnv.now));
    }
    gEnv.now+=250*Ms;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=204;
    CHECK(!recovery.watchdogTick(gEnv.now));
    gEnv.now+=250*Ms;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=205;
    CHECK(recovery.watchdogTick(gEnv.now));
    CHECK(recovery.pending() && recovery.stats().reports==1);

    // 3. Active shading/compute behind CP (RBBM_STATUS bit 22) survives past 500 ms and hangs at busyMs (10 s).
    initBin2(power,recovery,dcvs,c);
    CHECK(recovery.config().busyMs==10000);
    gOps.lastSubmitted=30;gOps.retired=29;
    gHw.at(A830PowerWinGpu,G(A8XX_CP_RB_RPTR))=300;
    gHw.at(A830PowerWinGpu,G(A8XX_RBBM_STATUS))=A8XX_RBBM_STATUS_CP_BUSY|A8XX_RBBM_STATUS_GPU_BUSY_IGN_AHB_CP;
    CHECK(!recovery.watchdogTick(gEnv.now));
    for(unsigned tick=0;tick<39;++tick) {
        gEnv.now+=250*Ms;
        CHECK(!recovery.watchdogTick(gEnv.now));   // 9.75 s elapsed with GPU_BUSY_IGN_AHB_CP
    }
    gEnv.now+=250*Ms;                              // 10.0 s elapsed
    CHECK(recovery.watchdogTick(gEnv.now));
    CHECK(recovery.pending() && recovery.stats().reports==1);
}

static void testThermalVoteRounding()
{
    A830PowerState power;
    A830Recovery recovery;
    A830Dcvs dcvs;
    A830DcvsConfig config;
    config.acd=true;
    initBin2(power,recovery,dcvs,config);
    sm8750thermal::envelope::GpuVote slot;
    unsigned attempts=0;
    bool online=true;
    auto vote=[&](unsigned khz) {
        ++attempts;
        if(online)adreno830_dcvs_set_ceiling(khz);
        return online;
    };
    auto update=[&](unsigned khz,unsigned required) {
        slot.update(khz,required,vote,adreno830_dcvs_park_if_above);
        dcvs.serviceTick(gEnv.now);
        return dcvs.khz(dcvs.ceiling());
    };

    CHECK(update(825000,0)==734000);
    online=false;
    CHECK(update(734000,734000)==734000);
    CHECK(update(734000,734000)==734000 && attempts==3);
    online=true;
    CHECK(update(734000,734000)==734000 && attempts==4);
    CHECK(update(0,0)==1100000);  // A permanent park would prevent this release.
    online=false;
    adreno830_dcvs_set_ceiling(525000);  // Another client holds a tighter slot.
    CHECK(update(734000,734000)==525000);
    adreno830_dcvs_set_ceiling(0);
    CHECK(update(734000,734000)==160000);  // An unprotected 1100 MHz bin still parks.
}

static void testOppMaxPublication()
{
    for (unsigned bin = 0; bin < 6; ++bin) {
        Adreno830OppMax published;
        A830VoteTables votes{};
        CHECK(published.mhz() == 0);
        for (unsigned i = 0; i < counts[bin]; ++i) {
            votes.level[i] = bins[bin][i];
            ++votes.levels;
            CHECK(published.mhz() == 0);
        }
        published.publish(votes);
        CHECK(published.mhz() == bins[bin][counts[bin] - 1].khz / 1000);
    }
}

/* The DCVS on the Xiaomi bin 2 table under a saturating load: the whole table (1100 MHz) with ACD, the fastest level without an ACD value
 * (342 MHz) without it, said so in ceilingWhy; the sensors decide nothing here (105 C reported, the ceiling unchanged): only the external
 * ceiling, the thermal control's, lowers it. */
static void testFullTableAndAcd()
{
    for (unsigned bin=0; bin<6; ++bin) {
        resetAll();
        A830PowerState power;
        A830Recovery recovery;
        A830Dcvs dcvs;
        gQueuePower=&power;
        CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
        CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
        power.start(1,2);
        A830DcvsConfig c;
        c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;
        const A830DcvsTable table={bins[bin],uint8_t(counts[bin]),kDdr,12};
        const Sm8750TsensIo sensors={nullptr,tsens};
        temperature=450;
        CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
        CHECK(dcvs.start()==kIOReturnSuccess);
        const auto step=[&] {
            gEnv.now+=16000000;
            gHw.busyTicks+=uint64_t(A830_XO_HZ)*16/1000;
            dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
            dcvs.serviceTick(gEnv.now);
        };
        for(unsigned i=0;i<20;++i)step();
        CHECK(dcvs.khz(dcvs.ceiling())==bins[bin][counts[bin]-1].khz && dcvs.stats().ceilingWhy==0);
        CHECK(dcvs.khz(dcvs.level())==bins[bin][counts[bin]-1].khz);
        if(bin==2)CHECK(dcvs.khz(dcvs.ceiling())==1100000);
        dcvs.setAcd(false);
        CHECK(dcvs.khz(dcvs.ceiling())==342000 && dcvs.stats().ceilingWhy==A830DcvsCeilingAcdOff);
        dcvs.setAcd(true);
        for(unsigned i=0;i<4;++i)step();
        temperature=1100;step();step();
        uint32_t flags=0;
        CHECK(adreno830_thermal_state(&flags)==1100 && (flags&A830ThermalEmergency) && !(flags&A830ThermalLimiting));
        CHECK(dcvs.ceiling()==counts[bin] && dcvs.khz(dcvs.level())==bins[bin][counts[bin]-1].khz);
        adreno830_dcvs_set_ceiling(342000);step();
        CHECK(dcvs.khz(dcvs.ceiling())==342000 && dcvs.khz(dcvs.level())==342000);
        CHECK(adreno830_thermal_state(&flags)==1100 && (flags&A830ThermalLimiting));
        adreno830_dcvs_set_ceiling(0);step();
        CHECK(dcvs.ceiling()==counts[bin]);
        temperature=450;
    }
}

/* A vote the GMU refuses keeps the level and goes again with the next window's decision (never ends the frequency changes); a vote
 * with no answer is a GMU failure for the recovery. */
static void testVoteFailures()
{
    resetAll();
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;
    initBin2(power,recovery,dcvs,c);
    const auto step=[&] {
        gEnv.now+=16000000;
        gHw.busyTicks+=uint64_t(A830_XO_HZ)*16/1000;
        dcvs.noteSubmit();++gOps.lastSubmitted;gOps.retired=gOps.lastSubmitted;
        dcvs.serviceTick(gEnv.now);
    };
    step();
    const uint8_t before=dcvs.level();
    gOps.fail["perfVote"]=kIOReturnIOError;
    step();
    CHECK(dcvs.stats().voteFailures==1 && dcvs.level()==before && !recovery.pending());
    const unsigned votes=gOps.count("perfVote");
    dcvs.serviceTick(gEnv.now);   /* the same decision: not sent again */
    CHECK(gOps.count("perfVote")==votes);
    for(unsigned i=0;i<20;++i)step();
    CHECK(dcvs.level()==14 && dcvs.stats().voteFailures==1);
    dcvs.setAcd(false);step();
    gOps.fail["perfVote"]=A830ReturnNotResponding;
    dcvs.setAcd(true);step();
    CHECK(dcvs.stats().voteTimeouts==1 && recovery.pending());
}

/* The idle votes: a failed Down is tried again after the next activity's quiet time, never given up for the boot; the system
 * suspend: a failed entry leaves the next sleep free to take part. */
static void testIdleAndSuspendFailures()
{
    A830IdleVotes v;
    uint64_t next=0;
    const uint64_t s=1000000000ull;
    CHECK(v.step(2*s,true,s/2,1000,&next)==A830IdleDown);
    v.done(A830IdleDown,false,2*s,s/2);
    CHECK(v.step(3*s,true,s/2,1000,&next)==A830IdleKeep && v.failures==1);
    CHECK(v.step(5*s,true,3*s,1000,&next)==A830IdleDown);
    v.done(A830IdleDown,true,5*s,3*s);
    CHECK(v.down && v.downs==1);
    CHECK(v.step(6*s,true,(11*s)/2,1000,&next)==A830IdleUp);
    v.done(A830IdleUp,false,6*s,(11*s)/2);
    CHECK(v.down && v.step(6*s,true,(11*s)/2,1000,&next)==A830IdleUp);
    v.done(A830IdleUp,true,6*s,(11*s)/2);
    CHECK(!v.down && v.ups==1);
    A830SuspendMachine m;
    CHECK(m.sleepWanted());
    m.sleepDone(A830SuspendFailed);
    CHECK(A830SuspendMachine::cancelWanted(A830SuspendFailed) && m.sleepWanted() && m.refusals==1);
    m.sleepDone(A830SuspendOk);
    CHECK(!m.sleepWanted() && m.wakeWanted());
}

/* A failed P1 slumber entry goes to the recovery; once the GPU is back, the next quiet period slumbers again. */
static void testSlumberAfterFailure()
{
    resetAll();
    A830PowerState power;A830Recovery recovery;
    gQueuePower=&power;
    A830PowerConfig pc;
    pc.slumber=A830SlumberFull;pc.idleMs=50;
    CHECK(power.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(1,2);
    gOps.fail["rsccSleep"]=kIOReturnTimeout;
    power.tick(gEnv.now);
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    CHECK(power.stats().failures==1 && recovery.pending());
    CHECK(recovery.runPending()==kIOReturnSuccess && power.phase()==A830PowerActive);
    const uint32_t entries=power.stats().entries;
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    gEnv.now+=100000000ull;
    power.tick(gEnv.now);
    CHECK(power.stats().entries==entries+1 && power.phase()==A830PowerSlumber);
}

static void testInputPrewakeAndBoost()
{
    constexpr uint64_t Ms=1000000ull;
    resetAll();
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    gQueuePower=&power;
    A830PowerConfig pc;
    pc.slumber=A830SlumberFull;pc.idleMs=500;pc.touchPrewake=true;
    CHECK(power.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
    power.start(1,2);
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;
    c.wakeBoostKhz=660000;c.wakeBoostMs=80;c.touchBoostKhz=734000;c.touchHoldMs=300;
    c.idleWindowMs=250;
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    temperature=450;
    CHECK(dcvs.init(c,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,&sensors)==kIOReturnSuccess);
    CHECK(dcvs.start()==kIOReturnSuccess);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1 && power.phase()==A830PowerActive);

    // 1. Active GPU: sm8750_gpu_input_boost wakes thread and jumps to 734 MHz immediately, then drops on time at 300 ms.
    const uint32_t wakesBefore=gEnv.wakes;
    sm8750_gpu_input_boost();
    CHECK(gEnv.wakes==wakesBefore+1);
    const uint64_t boostStart=gEnv.now;
    uint64_t next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==734000 && dcvs.stats().touchBoosts==1);
    gEnv.now=boostStart+299*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==734000 && next==boostStart+300*Ms);
    gEnv.now=boostStart+300*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1);

    // 2. Quiet past idleMs: enters full slumber; on ADRENO830_MACOS slumber must not schedule 16 ms touch polling.
    gEnv.now+=600*Ms;
    dcvs.serviceTick(gEnv.now);
    gEnv.now+=600*Ms;
    next=dcvs.serviceTick(gEnv.now);
    CHECK(power.phase()==A830PowerSlumber);
    CHECK(next>=gEnv.now+500*Ms);

    // 3. Input while asleep: sm8750_gpu_input_boost wakes DCVS and pre-wakes GPU at 734 MHz before any Metal submit.
    const uint32_t wakesSlumber=gEnv.wakes;
    sm8750_gpu_input_boost();
    CHECK(gEnv.wakes==wakesSlumber+1);
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(power.phase()==A830PowerActive && dcvs.khz(dcvs.level())==734000);

    // 4. Thermal/external ceiling still dominates touch boost.
    adreno830_dcvs_set_ceiling(525000);
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==525000);
    adreno830_dcvs_set_ceiling(0);
}

static void testActiveBusFloorAndIdleDrop()
{
    constexpr uint64_t Ms=1000000ull;
    // 1. Out-of-range activeBusFloor is rejected by init().
    {
        resetAll();
        A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
        CHECK(power.init(A830PowerConfig{},gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
        CHECK(recovery.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&power)==kIOReturnSuccess);
        power.start(1,2);
        A830DcvsConfig bad;
        bad.initialLevel=1;bad.initialBus=2;bad.activeBusFloor=12;
        static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
        CHECK(dcvs.init(bad,table,gIo,gPowerEnv,gDcvsOps,&power,&recovery,nullptr)==kIOReturnBadArgument);
    }

    // 2. Active rendering at 160-660 MHz holds GMU bus >= activeBusFloor (level 7 = 10,688 MB/s),
    //    higher OPPs keep their higher DT bus, and idle (64 ms quiet) drops GMU bus back to level 2.
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;
    c.wakeBoostKhz=0;c.activeBusFloor=7;
    initBin2(power,recovery,dcvs,c);

    // Active at floor (160 MHz, level 1): bus rises to 7 (10,688 MB/s) instead of DT level 2 (2,137 MB/s).
    gOps.lastSubmitted=1;gOps.retired=1;
    dcvs.noteSubmit();
    gEnv.now+=16*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(!dcvs.isIdle() && dcvs.level()==1 && dcvs.bus()==7);

    // Active at mid OPP (525 MHz, level 6): bus stays at 7 instead of DT level 4 (6,074 MB/s).
    dcvs.requestBoost(525000,100);
    gEnv.now+=16*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==525000 && dcvs.bus()==7);

    // Higher OPP (734 MHz, level 9): DT bus 8 (12,449 MB/s) > activeBusFloor 7 wins.
    dcvs.requestBoost(734000,100);
    gEnv.now+=16*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.khz(dcvs.level())==734000 && dcvs.bus()==8);

    // After boost expires + 64 ms quiet: idle_ sets and GMU bus drops back to level 2 (preserving 3.9 W idle).
    gEnv.now+=120*Ms;
    dcvs.serviceTick(gEnv.now);
    for(unsigned i=0;i<6;++i) {
        gEnv.now+=16*Ms;
        dcvs.serviceTick(gEnv.now);
    }
    CHECK(dcvs.isIdle() && dcvs.level()==1 && dcvs.bus()==bins[2][0].bus && dcvs.bus()==2);

    // Next submission clears idle_ and immediately restores bus = 7.
    gOps.lastSubmitted=2;gOps.retired=1;
    dcvs.noteSubmit();
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(!dcvs.isIdle() && dcvs.bus()==7);

    // Deadline boost at 342 MHz (bus_max = 3 < 7) must not lower bus below activeBusFloor (7).
    dcvs.noteFenceDeadline(2,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.deadlineBoostActive(gEnv.now) && dcvs.khz(dcvs.level())==342000 && dcvs.bus()==7);
    gOps.retired=2;

    // Park (pre-reset cooldown) drops both level and bus back to the lowest OPP's DT bus (level 2).
    dcvs.park();
    gEnv.now+=16*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==1 && dcvs.bus()==2);

    // 3. Full slumber wake target (HFI M9) includes activeBusFloor.
    resetAll();
    A830PowerState spower;A830Recovery srec;A830Dcvs sdcvs;
    gQueuePower=&spower;
    A830PowerConfig pc;pc.slumber=A830SlumberFull;pc.idleMs=200;pc.touchPrewake=true;
    CHECK(spower.init(pc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(srec.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&spower)==kIOReturnSuccess);
    spower.start(1,2);
    A830DcvsConfig sc;
    sc.acd=true;sc.sustainKhz=0;sc.initialLevel=1;sc.initialBus=2;
    sc.wakeBoostKhz=525000;sc.wakeBoostMs=80;sc.touchBoostKhz=660000;sc.touchHoldMs=300;
    sc.activeBusFloor=7;
    static const A830DcvsTable table={bins[2],uint8_t(counts[2]),kDdr,12};
    static const Sm8750TsensIo sensors={nullptr,tsens};
    CHECK(sdcvs.init(sc,table,gIo,gPowerEnv,gDcvsOps,&spower,&srec,&sensors)==kIOReturnSuccess);
    CHECK(sdcvs.start()==kIOReturnSuccess);
    gEnv.now+=300*Ms;sdcvs.serviceTick(gEnv.now);
    gEnv.now+=300*Ms;sdcvs.serviceTick(gEnv.now);
    CHECK(spower.phase()==A830PowerSlumber);
    sm8750_gpu_input_boost();
    gEnv.now+=1*Ms;
    sdcvs.serviceTick(gEnv.now);
    CHECK(spower.phase()==A830PowerActive && gOps.lastArgs.bus==7);

    // 4. Single-level table (knobCeiling_==1 && floor_==1 from init):
    //    - Wake with wakeBoostKhz=0 (submitLevel_ == targetLevel_ == 1) still raises HFI M9 bus to activeBusFloor (7).
    //    - park() refreshes wake targets even when knobCeiling_ and floor_ are already 1, so waking afterwards uses DT bus (2).
    static const Adreno830Level oneLevel[1]={{160000u,0x32u,2u,2u,2u,0u,0u}};
    static const A830DcvsTable oneTable={oneLevel,1,kDdr,12};
    resetAll();
    A830PowerState ppower;A830Recovery prec;A830Dcvs pdcvs;
    gQueuePower=&ppower;
    A830PowerConfig ppc;ppc.slumber=A830SlumberFull;ppc.idleMs=200;ppc.touchPrewake=true;
    CHECK(ppower.init(ppc,gIo,gPowerEnv,gPowerOps)==kIOReturnSuccess);
    CHECK(prec.init(A830RecoveryConfig{},gIo,gPowerEnv,gPowerOps,gRecoveryOps,&ppower)==kIOReturnSuccess);
    ppower.start(1,2);
    A830DcvsConfig pc1;
    pc1.acd=true;pc1.sustainKhz=0;pc1.initialLevel=1;pc1.initialBus=2;
    pc1.wakeBoostKhz=0;pc1.touchBoostKhz=0;pc1.activeBusFloor=7;
    CHECK(pdcvs.init(pc1,oneTable,gIo,gPowerEnv,gDcvsOps,&ppower,&prec,&sensors)==kIOReturnSuccess);
    CHECK(pdcvs.start()==kIOReturnSuccess);
    CHECK(pdcvs.knobCeiling()==1 && pdcvs.floorLevel()==1);
    gEnv.now+=300*Ms;pdcvs.serviceTick(gEnv.now);
    gEnv.now+=300*Ms;pdcvs.serviceTick(gEnv.now);
    CHECK(ppower.phase()==A830PowerSlumber);
    CHECK(ppower.wake(A830WakeSubmit)==kIOReturnSuccess);
    CHECK(gOps.lastArgs.level==1 && gOps.lastArgs.bus==7);
    gEnv.now+=300*Ms;pdcvs.serviceTick(gEnv.now);
    gEnv.now+=300*Ms;pdcvs.serviceTick(gEnv.now);
    CHECK(ppower.phase()==A830PowerSlumber);
    pdcvs.park();
    pdcvs.serviceTick(gEnv.now);
    CHECK(ppower.wake(A830WakeSubmit)==kIOReturnSuccess);
    CHECK(gOps.lastArgs.level==1 && gOps.lastArgs.bus==2);
}

static void testDisplayDcvsHooksBeforeStart()
{
    // Before dcvs.start() publishes gDcvs, display hooks are safe no-ops.
    resetAll();
    pagani_display_vsync(12345,0);
    pagani_display_late(50000000ull);
    pagani_display_underrun(1);
}

static void testDisplayDcvsHooks()
{
    constexpr uint64_t Ms=1000000ull;
    // Active TE pacing via pagani_display_vsync, fallback to timer after teTimeoutMs, late frame, and underrun floor.
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=1;c.initialBus=2;
    c.wakeBoostKhz=0;c.hostFloorKbps=kDdr[5];c.activeBusFloor=7;
    initBin2(power,recovery,dcvs,c);
    gOps.lastSubmitted=1;gOps.retired=1;
    dcvs.noteSubmit();
    gEnv.now+=1*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(!dcvs.isIdle() && dcvs.bus()==7);

    // Two 120 Hz TE ticks wake the service thread on the 2nd TE and advance a TE-paced window.
    const uint32_t wakesBefore=gEnv.wakes;
    const uint32_t windowsBefore=dcvs.stats().windows;
    gEnv.now+=8*Ms;
    pagani_display_vsync(1,0);
    CHECK(gEnv.wakes==wakesBefore);
    gEnv.now+=8*Ms;
    pagani_display_vsync(2,0);
    CHECK(gEnv.wakes==wakesBefore+1);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().windows==windowsBefore+1);

    // Late frame during a busy window raises lateFrames and lateBoosts.
    // 19.2 MHz XO clock: 16 ms = 307,200 ticks (> lateBusyPermille).
    gHw.busyTicks+=16ull*19200ull;
    const uint32_t lateBefore=dcvs.stats().lateFrames;
    const uint32_t lateBoostBefore=dcvs.stats().lateBoosts;
    pagani_display_late(100*Ms);
    gEnv.now+=8*Ms;pagani_display_vsync(3,0);
    gEnv.now+=8*Ms;pagani_display_vsync(4,0);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().lateFrames==lateBefore+1 && dcvs.stats().lateBoosts==lateBoostBefore+1);

    // Tighter 4 ms TE intervals (8 ms two-TE window) still wake on the 2nd TE and advance windows cleanly.
    const uint32_t tightWakes=gEnv.wakes;
    const uint32_t tightWindows=dcvs.stats().windows;
    const uint32_t tightLate=dcvs.stats().lateFrames;
    const uint32_t tightLateBoost=dcvs.stats().lateBoosts;
    gHw.busyTicks+=8ull*19200ull;
    pagani_display_late(50*Ms);
    gEnv.now+=4*Ms;
    pagani_display_vsync(5,0);
    CHECK(gEnv.wakes==tightWakes);
    gEnv.now+=4*Ms;
    pagani_display_vsync(6,0);
    CHECK(gEnv.wakes==tightWakes+1);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().windows==tightWindows+1);
    CHECK(dcvs.stats().lateFrames==tightLate+1 && dcvs.stats().lateBoosts==tightLateBoost+1);

    // After TE stops for teTimeoutMs + quiet idleMs + lateHoldMs (100 ms), DCVS falls back to timer and drops GMU bus back to 2.
    gEnv.now+=120*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.isIdle() && dcvs.level()==1 && dcvs.bus()==2);

    // Underrun raises host DDR floor from level 5 (6,671 MB/s) to level 6 (8,171 MB/s), then restores level 5 after hold.
    gOps.hostDdr.clear();
    pagani_display_underrun(1);
    gEnv.now+=1000*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().underruns==1 && dcvs.stats().floorRaises==1);
    CHECK(!gOps.hostDdr.empty() && gOps.hostDdr.back()==kDdr[6]);
    gEnv.now+=c.underrunHoldMs*Ms+1000*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(gOps.hostDdr.back()==kDdr[5]);
}

static void testOutOfOrderUnderruns()
{
    constexpr uint64_t Ms=1000000ull;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    A830DcvsConfig c;
    c.governor=false;c.fixedLevel=6;   // bin 2 level 6 (525 MHz): bus=4, bus_max=6
    c.acd=true;c.initialLevel=6;c.initialBus=4;c.hostFloorKbps=kDdr[5];
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.level()==6 && dcvs.bus()==4);

    // First report N+1 (2): raises host DDR floor once, does not enter busMax_.
    gOps.hostDdr.clear();
    pagani_display_underrun(2);
    gEnv.now+=1000*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().underruns==2 && dcvs.stats().floorRaises==1 && dcvs.stats().busMaxEntries==0);
    CHECK(!gOps.hostDdr.empty() && gOps.hostDdr.back()==kDdr[6] && dcvs.bus()==4);

    // Stale out-of-order report N (1) must be ignored: no regression, no fake streak, no busMax_ latch.
    pagani_display_underrun(1);
    gEnv.now+=1000*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().underruns==2 && dcvs.stats().busMaxEntries==0 && dcvs.bus()==4);

    // Newer report (3) raced by stale (2) before periodic() runs: advances to 3 without false repeat.
    pagani_display_underrun(3);
    pagani_display_underrun(2);
    gEnv.now+=1000*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().underruns==3 && dcvs.stats().busMaxEntries==0 && dcvs.bus()==4);

    // Genuine second consecutive increase (4) still latches busMax_ (bus 4 -> bus_max 6 on next steer()).
    pagani_display_underrun(4);
    gEnv.now+=1000*Ms;
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().underruns==4 && dcvs.stats().busMaxEntries==1);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.bus()==6);
}

static void testVideoPacingDamping()
{
    constexpr uint64_t Ms=1000000ull;
    constexpr uint64_t RefreshNs=8333333ull;   // 120 Hz
    A830DcvsConfig c;
    c.acd=true;c.sustainKhz=0;c.initialLevel=6;c.initialBus=4;   // 525 MHz
    c.wakeBoostKhz=734000;c.wakeBoostMs=80;c.touchBoostKhz=734000;c.touchHoldMs=300;
    A830PowerState power;A830Recovery recovery;A830Dcvs dcvs;
    initBin2(power,recovery,dcvs,c);
    dcvs.serviceTick(gEnv.now);

    // Calibrate 120 Hz TE period and play 10 frames at 60 fps (~16.67 ms apart, ~30% busy = fits in one refresh).
    gHw.busyTicks=0;
    uint32_t fence=1;
    for(unsigned i=0;i<10;++i) {
        dcvs.noteVsync();
        gEnv.now+=RefreshNs;
        dcvs.noteVsync();
        gEnv.now+=RefreshNs;
        gOps.lastSubmitted=fence;gOps.retired=fence-1;
        gHw.busyTicks+=uint64_t(19200ull*5);   // 5 ms busy per 16.67 ms (~300 permille)
        dcvs.noteSubmit();
        dcvs.serviceTick(gEnv.now);
        ++fence;
    }
    const uint32_t videoKhz=dcvs.khz(dcvs.level());
    const uint32_t boostsBefore=dcvs.stats().deadlineBoosts;
    // A late-phase fence deadline during steady 60 fps low-busy video must not double the clock to 1050/1100 MHz.
    gOps.lastSubmitted=fence;gOps.retired=fence-1;
    dcvs.noteFenceDeadline(fence,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==boostsBefore && !dcvs.deadlineBoostActive(gEnv.now));
    CHECK(dcvs.khz(dcvs.level())==videoKhz);

    // A 120 Hz animation submission (< 1.5 refreshes apart) clears slow-cadence damping immediately.
    gEnv.now+=RefreshNs;
    ++fence;
    gOps.lastSubmitted=fence;gOps.retired=fence-1;
    dcvs.noteSubmit();
    dcvs.noteFenceDeadline(fence,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==boostsBefore+1 && dcvs.deadlineBoostActive(gEnv.now));

    // Re-enter 60 fps slow cadence, then touch: active touchBoost must bypass damping.
    for(unsigned i=0;i<10;++i) {
        gEnv.now+=2*RefreshNs;
        ++fence;
        gOps.lastSubmitted=fence;gOps.retired=fence-1;
        gHw.busyTicks+=uint64_t(19200ull*5);
        dcvs.noteSubmit();
        dcvs.serviceTick(gEnv.now);
    }
    sm8750_gpu_input_boost();
    ++fence;
    gOps.lastSubmitted=fence;gOps.retired=fence-1;
    dcvs.noteFenceDeadline(fence,gEnv.now+1*Ms);
    dcvs.serviceTick(gEnv.now);
    CHECK(dcvs.stats().deadlineBoosts==boostsBefore+2 && dcvs.khz(dcvs.level())==1100000);
}

int main()
{
    testDisplayDcvsHooksBeforeStart();
    testOppMaxPublication();
    testFullTableAndAcd();
    testVoteFailures();
    testIdleAndSuspendFailures();
    testSlumberAfterFailure();
    testThermalVoteRounding();
    testDeadlineBoost();
    testVideoPacingDamping();
    testIdleExitWindow();
    testHangcheckAlignment();
    testInputPrewakeAndBoost();
    testActiveBusFloorAndIdleDrop();
    testDisplayDcvsHooks();
    testOutOfOrderUnderruns();
    std::printf("PASS: six fused tables to their tops (1100 MHz on bin 2), 342 MHz without ACD, no thermal decision of the DCVS's own, "
                "refused and unanswered votes, idle and suspend failures, slumber after a failure, deadline boost, idle-exit window, "
                "hangcheck, input pre-wake and boost\n");
}
