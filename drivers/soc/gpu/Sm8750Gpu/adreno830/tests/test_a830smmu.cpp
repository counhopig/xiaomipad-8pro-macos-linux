/* SPDX-License-Identifier: MIT */
/* The GPU and GMU use the real board context programmers and the paged GpuSpace over an MMU-500 register model.
 * host-test: A830Smmu.cpp NativeAdrenoSmmuContext.cpp NativeAdrenoGmuContext.cpp NativeAdrenoGpuContext.cpp ../core/GpuSpace.cpp ../core/GpuMemory.cpp */
#include "GmuHostMemory.h"
#include "A830SmmuModel.h"
#include "NativeAdrenoGpuContext.h"
#include "A830Regs.h"
#include <algorithm>
#include <cstdio>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
static A830SmmuModel model;
static unsigned cases;
uint64_t GpuNow()
{
    static uint64_t clock;
    return clock+=750;                                /* absolute ticks per native transaction */
}

static uint32_t sctlrRead() {return 0x167u;}
static uint32_t tcrOf(unsigned cb) {return cb==0?0xB5A03520u:0x80803520u;}
static uint32_t mair0() {return 0xFF44u;}

/* Every store the model receives through the recording I/O, in order. */
struct Store {
    uint32_t offset;uint64_t value;unsigned bits;
    bool operator==(const Store &o) const {return offset==o.offset && value==o.value && bits==o.bits;}
};
static std::vector<Store> stores;
struct Recorder {
    static int write32(void *c,size_t at,uint32_t v) {stores.push_back({uint32_t(at),v,32});return A830SmmuModel::write32(c,at,v);}
    static int write64(void *c,size_t at,uint64_t v) {stores.push_back({uint32_t(at),v,64});return A830SmmuModel::write64(c,at,v);}
};
static ArmSmmu4KIo recording;
/* The board configuration over the model just booted, its stores recorded. */
static A830SmmuConfig recordedConfig(A830SmmuHostPlatform &host,Adreno830Status *status,bool irqs=true)
{
    recording=model.io;recording.write32=Recorder::write32;recording.write64=Recorder::write64;
    stores.clear();
    A830SmmuConfig config=A830SmmuBoardConfig(model,host,status,irqs);
    config.io=&recording;
    return config;
}
static bool stored(uint32_t offset)
{
    return std::any_of(stores.begin(),stores.end(),[&](const Store &s) {return s.offset==offset;});
}
static void fault(void *cookie,const A830SmmuFault &f)
{
    auto *seen=static_cast<std::vector<A830SmmuFault> *>(cookie);
    seen->push_back(f);
}

/* Survey: the IDs of the SoC, the preferred slots, the boot values recorded; refusals for CLIENTPD, a SID already routed, a
 * route translating to CB0/CB2, IDs without 4K pages; a moved slot. Nothing is written. */
static void surveyCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    {
        model.boot(7,0x2,true);
        A830Smmu smmu;
        CHECK(smmu.survey(nullptr)==kIOReturnNotReady);
        CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnBusy);
        A830SmmuSurvey s{};
        CHECK(smmu.survey(&s)==kIOReturnSuccess && !model.writes);
        CHECK(s.idr0==0x4C017E18 && s.idr1==0x40000015 && s.idr2==0x5511 && s.scr0==0x002E0406);
        CHECK(s.smrs==24 && s.banks==21 && s.global_pages==32 && s.output_bits==36);
        CHECK(s.slot_gpu==0 && s.slot_lpac==3 && s.slot_gmu==1);
        CHECK(s.s2cr[5]==0x03000018 && !s.smr[5] && s.sgfsr==2 && (s.sacr&(1u<<26)));
        CHECK((s.warnings&A830SmmuWarnCacheLock));
        CHECK((s.warnings&A830SmmuWarnGlobalFault));
        CHECK((s.warnings&A830SmmuWarnBankEnabled));
        CHECK(!(s.warnings&A830SmmuWarnUsfcfg) && !(s.warnings&A830SmmuWarnSlotMoved));
        CHECK((s.cb_sctlr[0]&0x41)==0x41 && (s.cb_fsr[2]&0xA));   /* random boot values, recorded */
        CHECK(status.sticky[0]==2);
        smmu.fillStatus(&status);
        CHECK(status.aux[0]==(0x4C017E18ull|uint64_t(0x40000015)<<32));
        CHECK(status.aux[1]==(0x5511ull|uint64_t(0x002E0406)<<32));
        CHECK(status.smmu_slots==(0|3u<<8|1u<<16));
        CHECK(((status.aux[3]>>32)&0xFFFFFF)==status.smmu_slots);
        CHECK(uint32_t(status.aux[3])==0x03000018);
        /* The aperture outcome rides in bits 56-58 (M14 P0): recorded, not run yet. */
        CHECK((status.aux[3]>>A830StatusApertureShift)==4);
        CHECK(status.aux[3]==(0x03000018ull|uint64_t(status.smmu_slots)<<32|A830StatusAperture(0)));
        ++cases;
    }
    {
        model.boot(8);model.at(0x00)|=1;   /* CLIENTPD: every stream would bypass */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnUnsupported && !model.writes);
        CHECK(smmu.failure().step==A830SmmuStepScr0 && smmu.failure().reason==A830ReasonUnexpectedState);
        CHECK(smmu.failure().reg==0x3DA0000 && smmu.failure().value==0x002E0407);
        CHECK(!smmu.programmer());
        ++cases;
    }
    {
        model.boot(9);model.at(0x800+4*7)=0x80000000|0x10005;   /* slot 7: SID 5 with mask 1 covers SID 5 */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnBusy && smmu.failure().step==A830SmmuStepSlots);
        CHECK(smmu.failure().reason==A830ReasonSmmuRoute);
        CHECK(smmu.failure().reg==0x3DA0800+4*7);
        CHECK(smmu.failure().expect==5);
        ++cases;
    }
    {
        model.boot(10);model.at(0x800+4*9)=0x80000000|0x40;model.at(0xC00+4*9)=0x00000302;   /* someone translates to CB2 */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnBusy && smmu.failure().reason==A830ReasonSmmuRoute);
        CHECK(smmu.failure().reg==0x3DA0C00+4*9 && smmu.failure().value==0x302);
        ++cases;
    }
    {
        model.boot(11);model.at(0x24)|=1u<<31;   /* 64 KiB pages */
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(smmu.survey(nullptr)==kIOReturnUnsupported && smmu.failure().step==A830SmmuStepIds);
        model.boot(11);model.at(0x28)&=~(1u<<12);   /* no 4K granule */
        A830Smmu other;CHECK(other.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        CHECK(other.survey(nullptr)==kIOReturnUnsupported && other.failure().reg==0x3DA0028);
        ++cases;
    }
    {
        /* Preferred GPU slot 0 and LPAC slot 3 hold unrelated streams: the lowest invalid slots, never 2. */
        model.boot(12);model.at(0x800)=0x80000000|0x200;model.at(0x800+12)=0x80000000|0x201;model.at(0xC00)=0x10000;
        A830Smmu smmu;CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
        A830SmmuSurvey s{};CHECK(smmu.survey(&s)==kIOReturnSuccess);
        CHECK(s.slot_gpu==4 && s.slot_lpac==5 && s.slot_gmu==1 && (s.warnings&A830SmmuWarnSlotMoved));
        CHECK(smmu.gpuStream().slot==4);
        CHECK(smmu.lpacStream().slot==5);
        CHECK(smmu.lpacStream().sid==1);
        CHECK(smmu.gmuStream().cb==2);
        ++cases;
    }
}

/* Global registers, cache lock and fault delivery before the contexts are enabled. */
static void globalAndResetCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(21,0x2,true);
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.releaseCacheLock()==kIOReturnSuccess && !(model.at(0x10)&(1u<<26)));
    CHECK(smmu.clearGlobalFault()==kIOReturnSuccess && model.at(0x48)==2 && status.sticky[0]==2);   /* write-back ignored */
    model.sgfsr_write_ignored=false;
    CHECK(smmu.clearGlobalFault()==kIOReturnSuccess && model.at(0x48)==0);
    /* The interrupts need the resets first. */
    CHECK(smmu.attachIrqs()==0);
    CHECK(host.lines.empty());
    CHECK((status.irq_off&(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu)));
    CHECK(smmu.resetBank(2)==kIOReturnSuccess && smmu.resetBank(0)==kIOReturnSuccess);
    CHECK(model.at(A830SmmuModel::cb(0))==0 && model.at(A830SmmuModel::cb(2))==0);
    CHECK(!(model.at(A830SmmuModel::cb(0)+0x58)&0xC00001FE));
    CHECK(!(model.at(A830SmmuModel::cb(2)+0x58)&0xC00001FE));
    CHECK(smmu.attachIrqs()==2);
    CHECK(host.lines.size()==2);
    CHECK(host.lines[0].intid==710);
    CHECK(host.lines[1].intid==712);
    CHECK(!(status.irq_off&(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu)));
    CHECK(smmu.attachIrqs()==2 && host.lines.size()==2);   /* never attached twice */
    model.fault(0,0x2,0x1234000,0);
    CHECK(host.fire(710)==1 && !(model.at(A830SmmuModel::cb(0)+0x58)&0xC00001FE));
    CHECK(!status.smmu_faults && !host.notifies && smmu.drainFaults(nullptr,nullptr)==0);
    /* A reset bank whose SCTLR does not read 0 stops S3. */
    model.boot(22);
    A830Smmu stuck;
    CHECK(stuck.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(stuck.survey(nullptr)==kIOReturnSuccess);
    CHECK(stuck.resetBank(30)==kIOReturnBadArgument);
    ++cases;
}

static void stormAndPollCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(41);
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.resetBank(2)==kIOReturnSuccess && smmu.resetBank(0)==kIOReturnSuccess);
    CHECK(smmu.attachIrqs()==2u && host.lines.size()==2u);
    CHECK(smmu.claimStream({0,0,0})==kIOReturnSuccess);
    ArmSmmu4KContextImage image{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A000000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    CHECK(smmu.programContext(0,image,0x303,0,&rb)==kIOReturnSuccess);
    CHECK(!rb.mismatch);
    CHECK(rb.sctlr==sctlrRead());
    CHECK(rb.tcr2==0x38071);
    CHECK(smmu.routeStream({0,0,0})==kIOReturnSuccess);
    model.fault(0,0x2,0x1000,0);
    CHECK(host.fire(710)==1);
    std::vector<A830SmmuFault> seen;
    CHECK(smmu.drainFaults(fault,&seen)==1 && !seen.back().sampled);   /* no callback bound */
    /* A level line nobody clears (the status stays the same fault): 64 times and it is off. */
    CHECK(host.fire(710,63)==63 && !(status.irq_off&A830SmmuIrqOffGpu));
    for(unsigned i=0;i<63;++i)model.fault(0,0x2,0x1000,0);
    unsigned ran=0;
    for(unsigned i=0;i<200 && host.lines[0].enabled;++i) {model.at(A830SmmuModel::cb(0)+0x58)=0;ran+=host.fire(710);}
    CHECK(!host.lines[0].enabled);
    CHECK((status.irq_off&A830SmmuIrqOffGpu));
    CHECK(smmu.storms()==1);
    CHECK(host.disables==1);
    CHECK(!(model.at(A830SmmuModel::cb(0))&A830_SMMU_SCTLR_CFIE) && ran);
    /* Polled now: the next fault is found once a second by the DCVS thread. */
    model.fault(0,0x8,0x2000,0);
    const uint32_t before=status.smmu_faults;
    smmu.poll();
    CHECK(status.smmu_faults==before+1 && !(model.at(A830SmmuModel::cb(0)+0x58)&0xC00001FE));
    CHECK(smmu.drainFaults(fault,&seen)==1 && seen.back().polled && seen.back().far==0x2000 && !seen.back().sampled);
    CHECK(smmu.restoreIrqs()==1);
    CHECK(host.lines[0].enabled);
    CHECK(!(status.irq_off&A830SmmuIrqOffGpu));
    CHECK(host.enables==1);
    CHECK(model.at(A830SmmuModel::cb(0))&A830_SMMU_SCTLR_CFIE);
    /* No SPI interface: nothing wired, both banks polled. */
    model.boot(42);
    Adreno830Status quiet{};
    A830Smmu unwired;
    CHECK(unwired.init(A830SmmuBoardConfig(model,host,&quiet,false))==kIOReturnSuccess);
    CHECK(unwired.survey(nullptr)==0);
    CHECK(unwired.resetBank(0)==0 && unwired.resetBank(2)==0 && unwired.attachIrqs()==0);
    CHECK((quiet.irq_off&(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu))==(A830SmmuIrqOffGpu|A830SmmuIrqOffGmu));
    model.fault(2,0x2,0x60000000,5);
    unwired.poll();   /* the GMU bank is not enabled yet: cleared, not counted */
    CHECK(!quiet.smmu_faults && !(model.at(A830SmmuModel::cb(2)+0x58)&0xC00001FE));
    /* An SPI without the right group, priority or trigger must be polled. */
    model.boot(43);
    A830SmmuHostPlatform bad;bad.readback=0xA001;
    Adreno830Status other{};
    A830Smmu badwired;
    CHECK(badwired.init(A830SmmuBoardConfig(model,bad,&other))==kIOReturnSuccess);
    CHECK(badwired.survey(nullptr)==0);
    CHECK(badwired.resetBank(0)==0);
    CHECK(badwired.resetBank(2)==0);
    CHECK(badwired.attachIrqs()==0);
    CHECK(bad.lines.size()==2u);
    CHECK(other.irq_off&A830SmmuIrqOffGpu);
    ++cases;
}

/* TLB synchronization (ARCHITECTURE 4.6.4): ten spins, then 1, 2, 4 ... us; a sync still busy after one second fails the step with
 * the timeout reason and keeps the bank disabled. Step 12 is TLBIALL. */
static void tlbCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(51);model.tlb_busy=20;
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.claimStream({0,0,0})==kIOReturnSuccess);
    ArmSmmu4KContextImage image{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A000000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    host.delays=0;host.delayed=0;
    CHECK(smmu.programContext(0,image,0x303,0,&rb)==kIOReturnSuccess);
    CHECK(host.delays==10 && host.delayed==(1u+2+4+8+16+32+64+128+256+512));
    CHECK(model.tlbiall==1 && !model.tlbiasid && model.tlbsync==1);
    model.tlb_stuck=true;
    A830Smmu stuck;
    model.boot(52);model.tlb_busy=2;model.tlb_stuck=true;
    CHECK(stuck.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(stuck.survey(nullptr)==kIOReturnSuccess);
    const uint64_t start=host.clock;
    CHECK(stuck.programContext(0,image,0x303,0,&rb)==kIOReturnTimeout);
    CHECK(stuck.failure().step==A830SmmuStepGpu+A830SmmuStepTlb);
    CHECK(stuck.failure().reason==A830ReasonTimeout);
    CHECK(host.clock-start>=1000000 && host.clock-start<1001024 && stuck.tlbTimeouts()==1);
    CHECK(!(model.at(A830SmmuModel::cb(0))&1));   /* never enabled */
    model.tlb_stuck=false;model.tlb_busy=2;
    /* A ttbr1 with a different ASID or an unaligned table is refused before any write. */
    CHECK(smmu.programContext(0,image,0x303,uint64_t(2)<<48|0x9B000000,&rb)==kIOReturnBadArgument);
    CHECK(smmu.programContext(0,image,0x303,uint64_t(1)<<48|0x9B000800,&rb)==kIOReturnBadArgument);
    ++cases;
}

/* Step-14 tolerance rules and the refusals around them: a TCR write the hardware drops disables the bank again and names
 * the register; an ACTLR write ignored under CACHE_LOCK is only recorded. */
static void readbackCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(61,0,true);   /* CACHE_LOCK left set: ACTLR does not take 0x303 */
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.releaseCacheLock()==kIOReturnSuccess && (model.at(0x10)&(1u<<26))==0u);
    model.at(0x10)|=1u<<26;   /* CACHE_LOCK set when CB0 is programmed */
    CHECK(smmu.resetBank(0)==kIOReturnSuccess && smmu.claimStream({0,0,0})==kIOReturnSuccess);
    const uint32_t actlr=model.at(A830SmmuModel::cb(0)+4);
    ArmSmmu4KContextImage image{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A000000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    CHECK(smmu.programContext(0,image,0x303,0,&rb)==kIOReturnSuccess);
    CHECK(rb.actlr==actlr);
    CHECK(actlr!=0x303);
    CHECK(smmu.bankState(0)->actlr_read==actlr);
    CHECK(smmu.bankState(0)->enabled);
    CHECK(smmu.bankState(0)->actlr==0x303);
    CHECK((actlr&0x20) || smmu.discardPage(0,0x9A400000)==kIOReturnUnsupported);
    /* Route before the bank is programmed is refused; the S2CR keeps FAULT. */
    A830Smmu early;
    model.boot(62);
    CHECK(early.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(early.survey(nullptr)==kIOReturnSuccess);
    CHECK(early.claimStream({1,2,5})==kIOReturnSuccess);
    CHECK(model.at(0xC00+4)==0x20300);
    CHECK(model.at(0x800+4)==0x80000005);
    CHECK(early.routeStream({1,2,5})==kIOReturnNotReady && model.at(0xC00+4)==0x20300);
    CHECK(early.claimStream({1,2,6})==kIOReturnBusy && early.claimStream({4,2,5})==kIOReturnBusy);
    /* A dropped TCR write: step 7 of the GMU bank, the bank left disabled. */
    struct Dropper {static int write32(void *c,size_t at,uint32_t v)
        {if(at==A830SmmuModel::cb(2)+0x30)return 0;return A830SmmuModel::write32(c,at,v);}};
    model.boot(63);   /* the claims above left SID 5 routed: a fresh boot */
    ArmSmmu4KIo dropping=model.io;dropping.write32=Dropper::write32;
    A830SmmuConfig config=A830SmmuBoardConfig(model,host,&status);config.io=&dropping;
    A830Smmu dropped;
    CHECK(dropped.init(config)==kIOReturnSuccess && dropped.survey(nullptr)==kIOReturnSuccess);
    CHECK(dropped.claimStream({1,2,5})==kIOReturnSuccess);
    CHECK(dropped.programContext(2,image,0x303,0,&rb)==kIOReturnIOError);
    CHECK(dropped.failure().step==A830SmmuStepGmu+A830SmmuStepTcr);
    CHECK(dropped.failure().reason==A830ReasonReadback);
    CHECK(dropped.failure().reg==0x3DA0000+A830SmmuModel::cb(2)+0x30);
    CHECK(dropped.failure().expect==tcrOf(2));
    CHECK(!(model.at(A830SmmuModel::cb(2))&1) && dropped.routeStream({1,2,5})==kIOReturnNotReady);
    CHECK(model.aborts==0 && model.violations==0);
    ++cases;
}

/* Slumber with CX collapsed (M13): the SMMU comes back with boot values; routesIntact says so and restore() replays the
 * take-over from the recorded images over the unchanged tables. */
static void restoreCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(71);
    A830Smmu smmu;
    CHECK(smmu.init(A830SmmuBoardConfig(model,host,&status))==kIOReturnSuccess);
    CHECK(smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.resetBank(2)==0 && smmu.resetBank(0)==0);
    ArmSmmu4KContextImage gmuImage{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(3)<<48|0x9A100000,uint64_t(3)<<48};
    ArmSmmu4KContextImage gpuImage{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,uint64_t(1)<<48|0x9A200000,uint64_t(1)<<48};
    A830SmmuReadback rb;
    CHECK(smmu.claimStream(smmu.gmuStream())==0 && smmu.programContext(2,gmuImage,0x303,0,&rb)==0);
    CHECK(smmu.routeStream(smmu.gmuStream())==0);
    CHECK(smmu.claimStream(smmu.gpuStream())==0);
    CHECK(smmu.programContext(0,gpuImage,0x303,uint64_t(1)<<48|0x9A300000,&rb)==0);
    CHECK(smmu.routeStream(smmu.gpuStream())==0);
    CHECK(smmu.attachLpac(3,1,0)==0);
    CHECK(smmu.grantAperture(0)==0);
    /* The page whose writes are lost: its address, then the bit beside what the bank's ACTLR has. */
    CHECK(smmu.discardPage(0,0x9A400800)==kIOReturnBadArgument && smmu.discardPage(1,0x9A400000)==kIOReturnBadArgument);
    CHECK(smmu.discardPage(0,0x89A400000)==kIOReturnSuccess);
    CHECK(model.at64(0x6008)==0x89A400000 && model.at(A830SmmuModel::cb(0)+4)==0x323 && model.at(A830SmmuModel::cb(2)+4)==0x303);
    CHECK(smmu.routesIntact() && smmu.save()==kIOReturnSuccess);
    const uint32_t cb0=A830SmmuModel::cb(0),cb2=A830SmmuModel::cb(2);
    const uint64_t ttbr1=uint64_t(1)<<48|0x9A300000;
    CHECK(model.at(cb0+0x30)==tcrOf(0) && model.at64(cb0+0x28)==ttbr1 && model.at(cb0+0x38)==mair0());
    model.boot(72);   /* CX collapsed: boot values again */
    CHECK(!smmu.routesIntact());
    const unsigned apertures=host.apertures;
    CHECK(smmu.restore()==kIOReturnSuccess && smmu.routesIntact() && host.apertures==apertures+1);
    CHECK(model.at(0xC00)==0x300);
    CHECK(model.at(0xC00+4)==0x302);
    CHECK(model.at(0xC00+12)==0x300);
    CHECK(model.at(0x800+12)==0x80000001);
    CHECK(model.at(cb0+0x30)==tcrOf(0));
    CHECK(model.at64(cb0+0x20)==gpuImage.ttbr0);
    CHECK(model.at(cb0)==sctlrRead());
    CHECK(model.at64(cb0+0x28)==ttbr1);
    CHECK(model.at(cb2+0x30)==tcrOf(2));
    CHECK(model.at(cb2)==sctlrRead());
    CHECK(model.at(cb2+0x38)==mair0());
    CHECK(model.at(cb2+4)==0x303u && model.at(cb0+4)==0x323);
    CHECK(model.at64(0x6008)==0x89A400000);
    CHECK(model.at64(cb2+0x20)==gmuImage.ttbr0 && model.aborts==0 && model.violations==0);
    /* Releasing one stream: FAULT and its bank off, its TLB invalidated. */
    CHECK(smmu.release(smmu.gmuStream())==kIOReturnSuccess);
    CHECK(model.at(0xC00+4)==0x20300);
    CHECK(!model.at(cb2));
    CHECK(model.tlbiall==3 && !model.tlbiasid);
    ++cases;
}

/* Store ordering and access widths at both context banks. */
static void sequenceCases()
{
    Adreno830Status status{};
    A830SmmuHostPlatform host;
    model.boot(91);
    A830Smmu smmu;
    CHECK(smmu.init(recordedConfig(host,&status))==kIOReturnSuccess);
    CHECK(smmu.survey(nullptr)==kIOReturnSuccess);
    const ArmSmmu4KContextImage kit{0x1F300,1,0x80803520,0x38011,0xFF44,0,0x1167,0,0,0};
    const uint32_t sync=0xFFFFFFFFu;
    for(unsigned cb:{2u,0u}) {
        const uint64_t guard=cb?0:(uint64_t(1)<<48|0x9A300000ull);
        ArmSmmu4KContextImage image=kit;
        image.ttbr0=uint64_t(cb+1)<<48|(cb?0x9A100000ull:0x9A200000ull);image.ttbr1=uint64_t(cb+1)<<48;
        const uint32_t off=A830SmmuModel::cb(cb);
        const uint64_t ttbr1=guard;
        const uint32_t tcr=tcrOf(cb);
        stores.clear();
        A830SmmuReadback rb;
        CHECK(smmu.programContext(cb,image,0x303,guard,&rb)==kIOReturnSuccess && !rb.mismatch);
        std::vector<Store> want={{off,0,32}};
        want.push_back({off+4,0x303,32});
        const std::vector<Store> rest={{0x1800+4*cb,1,32},{0x1000+4*cb,0x1F300,32},{off+0x10,0x38011,32},{off+0x30,tcr,32},
            {off+0x20,uint32_t(image.ttbr0),32},{off+0x24,uint32_t(image.ttbr0>>32),32},{off+0x28,uint32_t(ttbr1),32},
            {off+0x2C,uint32_t(ttbr1>>32),32},{off+0x38,mair0(),32},{off+0x3C,0,32},{off+0x58,0xC00001FE,32},
            Store{off+0x618,0xFFFFFFFF,32},{off+0x7F0,sync,32},
            {off,0x1167u,32}};
        want.insert(want.end(),rest.begin(),rest.end());
        CHECK(stores==want);
        CHECK(rb.sctlr==sctlrRead());
        CHECK(rb.tcr==tcr);
        CHECK(rb.mair0==mair0());
        CHECK(rb.mair1==0);
        CHECK(rb.ttbr1==ttbr1);
        CHECK(rb.ttbr0==image.ttbr0);
        CHECK(smmu.bankState(cb)->actlr==0x303 && smmu.bankState(cb)->image.tcr==tcr);
    }
    /* The VM's TLB I/O on CB0 (ASID 1): two TLBIVAL, a TLBIALL, a TLBIASID, the TLBSYNC; then a global store passes as is. */
    const ArmSmmu4KIo *io=smmu.tableIo();
    const uint32_t off0=A830SmmuModel::cb(0);
    stores.clear();
    CHECK(!io->write64(io->cookie,off0+0x620,uint64_t(1)<<48|0x20000));
    CHECK(!io->write64(io->cookie,off0+0x620,uint64_t(1)<<48|0x20001));
    CHECK(!io->write32(io->cookie,off0+0x618,0) && !io->write32(io->cookie,off0+0x610,1));
    CHECK(!io->write32(io->cookie,off0+0x7F0,0xFFFFFFFF));
    CHECK(stores==(std::vector<Store>{{off0+0x620,uint64_t(1)<<48|0x20000,64},{off0+0x620,uint64_t(1)<<48|0x20001,64},
                                          {off0+0x618,0,32},{off0+0x610,1,32},{off0+0x7F0,0xFFFFFFFF,32}}));
    uint32_t busy=1;
    for(unsigned i=0;i<4 && busy;++i)CHECK(!io->read32(io->cookie,off0+0x7F4,&busy));
    CHECK(!busy);
    stores.clear();
    CHECK(!io->write32(io->cookie,0x800+4*20,0));
    CHECK(stores==(std::vector<Store>{{0x800+4*20,0,32}}));
    /* Disabling CB2: SCTLR 0, then the bank's invalidation (ASID 3) and sync. */
    stores.clear();
    const uint32_t off2=A830SmmuModel::cb(2);
    CHECK(smmu.disableBank(2)==kIOReturnSuccess);
    CHECK(stores==(std::vector<Store>{{off2,0,32},Store{off2+0x618,0xFFFFFFFF,32},
                                      {off2+0x7F0,sync,32}}));
    CHECK(model.aborts==0 && model.violations==0);
    ++cases;
}

/* The device binding on an ordinary page: offsets, widths and the values travel unchanged; out-of-range and unaligned
 * accesses are refused. */
static void mmioCases()
{
#if defined(__aarch64__)
    alignas(4096) static uint32_t page[0x2000/4];
    A830SmmuMmio mmio{reinterpret_cast<volatile uint8_t *>(page),sizeof page};
    ArmSmmu4KIo io;
    CHECK(A830SmmuBindMmio(&mmio,&io)==kIOReturnSuccess && io.register_bytes==sizeof page);
    CHECK(!io.write32(io.cookie,0x10,0));
    CHECK(!io.write32(io.cookie,0x14,0xDEADBEEF));
    CHECK(page[5]==0xDEADBEEF);
    CHECK(!page[4]);
    CHECK(!io.write64(io.cookie,0x620,0x0001000000012345ull));
    CHECK(page[0x620/4]==0x12345);
    CHECK(page[0x624/4]==0x10000);
    uint32_t v=0;uint64_t w=0;
    CHECK(!io.read32(io.cookie,0x14,&v));
    CHECK(v==0xDEADBEEF);
    CHECK(!io.read64(io.cookie,0x620,&w));
    CHECK(w==0x0001000000012345ull);
    CHECK(io.write32(io.cookie,0x2000,1));
    CHECK(io.write64(io.cookie,0x624,1));
    CHECK(io.read32(io.cookie,0x2,&v));
    CHECK(!io.barrier(io.cookie));
    A830SmmuMmio unaligned{reinterpret_cast<volatile uint8_t *>(page)+8,0x1000};
    CHECK(A830SmmuBindMmio(&unaligned,&io)==kIOReturnBadArgument);
    CHECK(A830SmmuBindMmio(nullptr,&io)==kIOReturnBadArgument);
#endif
    ++cases;
}

/* Walk the actual three-level, 4 KiB tables in host RAM, independently of the paged kit. */
static uint64_t leafOf(unsigned cb,uint64_t iova)
{
    uint64_t entry=model.at64(model.cb(cb)+0x20);
    for(unsigned shift:{30u,21u,12u}) {
        const uint8_t *table=ram.at(entry&UINT64_C(0xFFFFFFFFF000));
        CHECK(table);
        std::memcpy(&entry,table+((iova>>shift)&511)*sizeof entry,sizeof entry);
        if(!entry)return 0;
        CHECK((entry&3)==3);
    }
    return entry;
}

static GpuSpace *gmuSpace;
static IOReturn mapGmu(GpuSpace *space)
{
    CHECK(space);
    CHECK(!space->dead());
    CHECK(!space->rangeCount());
    CHECK(space->tableBytes()>=GpuPageSize);
    gmuSpace=space;
    return kIOReturnSuccess;
}

static void takeOverCases()
{
    /* These kernel objects live for one boot. The ranges and mappings owned by users of the space are released below. */
    static Adreno830Status status{};
    static A830SmmuHostPlatform host;
    static A830Smmu smmu;
    static NativeAdrenoGmuContext gmu;
    static NativeAdrenoGpuContext gpu;
    host.fenced=true;host.ring=2;host.completed=7;host.issued=9;host.mmio_reads=&model.reads;
    model.boot(31,0x2,true);
    CHECK(smmu.init(recordedConfig(host,&status))==kIOReturnSuccess);
    CHECK(smmu.survey(nullptr)==kIOReturnSuccess);
    CHECK(smmu.releaseCacheLock()==kIOReturnSuccess);
    CHECK(smmu.clearGlobalFault()==kIOReturnSuccess);
    CHECK(smmu.resetBank(2)==kIOReturnSuccess);
    CHECK(smmu.resetBank(0)==kIOReturnSuccess);
    CHECK(smmu.attachIrqs()==2);
    auto *programmer=smmu.programmer();
    CHECK(programmer);
    CHECK(programmer->id2==0x5511);
    CHECK(programmer->io==smmu.tableIo());
    const uint32_t cb2=model.cb(2),cb0=model.cb(0);
    NativeAdrenoGmuContextReport report;
    NativeAdrenoGmuContextConfig gmuConfig{programmer,2,3,smmu.gmuStream().slot,5,nullptr};
    CHECK(gmu.bringUp(gmuConfig,&report)==kIOReturnBadArgument);
    gmuConfig.map=mapGmu;
    CHECK(gmu.bringUp(gmuConfig,&report)==kIOReturnSuccess);
    CHECK(report.step==NativeAdrenoGmuContext::Ready);
    CHECK(report.status==0);
    CHECK(report.output_bits==36);
    CHECK(report.streams==1);
    CHECK(report.program.context_offset==cb2);
    CHECK(report.program.actlr==0x303);
    CHECK(report.program.actlr_read==0x303);
    CHECK(model.at(0x804)==0x80000005);
    CHECK(model.at(0xC04)==0x302);
    CHECK(model.at(cb2)==0x167);
    CHECK(model.at(cb2+4)==0x303);
    CHECK(model.at(cb2+0x30)==0x80803520);
    CHECK(model.at(cb2+0x38)==0xFF44);
    CHECK(model.at(cb2+0x3C)==0);
    CHECK((model.at64(cb2+0x20)>>48)==3);
    CHECK(stored(cb2+4));
    CHECK(gmu.bringUp(gmuConfig,&report)==kIOReturnBusy);
    CHECK(gmuSpace);
    GpuRange code,hfi,past;
    GpuMemory page;
    CHECK(page.allocate(4096,36,true)==0);
    CHECK(gmuSpace->reserveAt(&past,GmuContextApertureBytes,4096)==kIOReturnBadArgument);
    CHECK(gmuSpace->reserveAt(&code,0x4000,4096)==0);
    CHECK(gmuSpace->reserveAt(&hfi,0x60008000,4096)==0);
    CHECK(gmuSpace->map(&code,page,{ArmSmmu4KRead|ArmSmmu4KExecute|ArmSmmu4KPrivileged,false})==0);
    CHECK(gmuSpace->map(&hfi,page,{ArmSmmu4KRead|ArmSmmu4KWrite|ArmSmmu4KPrivileged,false})==0);
    CHECK(leafOf(2,code.iova)==(page.spans()[0].physical|0xE83));
    CHECK(leafOf(2,hfi.iova)==(page.spans()[0].physical|0x60000000000E03ull));
    CHECK(!leafOf(2,0x5000));

    NativeAdrenoGpuContextConfig gpuConfig{programmer,0,1,smmu.gpuStream().slot,smmu.lpacStream().slot,0,1};
    NativeAdrenoGpuBuffer buffers[GpuBufferCount];
    CHECK(gpu.buffers(buffers)==kIOReturnNotReady);
    auto bad=gpuConfig;
    bad.lpac_slot=bad.slot;
    CHECK(gpu.bringUp(bad,&report)==kIOReturnBadArgument);
    bad=gpuConfig;
    bad.lpac_sid=bad.sid;
    CHECK(gpu.bringUp(bad,&report)==kIOReturnBadArgument);
    /* A 39-bit address space is mandatory. A narrower stage-1 walk must refuse before touching a stream. */
    const unsigned written=model.writes;
    for(uint32_t ubs:{0u,1u,6u}) {
        auto narrow=*programmer;
        narrow.id2=(narrow.id2&~0xF00u)|(ubs<<8);
        NativeAdrenoGpuContext refused;
        bad=gpuConfig;
        bad.programmer=&narrow;
        CHECK(refused.bringUp(bad,&report)==kIOReturnUnsupported);
        CHECK(report.status==kIOReturnUnsupported);
        CHECK(report.streams==0);
        CHECK(model.writes==written);
    }
    CHECK(gpu.bringUp(gpuConfig,&report)==0);
    CHECK(report.step==NativeAdrenoGpuContext::Ready);
    CHECK(report.status==0);
    CHECK(report.streams==2);
    CHECK(report.output_bits==36);
    CHECK(report.program.context_offset==cb0);
    CHECK(report.program.actlr==0x303);
    CHECK(report.program.actlr_read==0x303);
    CHECK(gpu.outputBits()==36);
    CHECK(gpu.bringUp(gpuConfig,&report)==kIOReturnBusy);
    CHECK(model.at(0x800)==0x80000000);
    CHECK(model.at(0xC00)==0x300);
    CHECK(model.at(0x80C)==0x80000001);
    CHECK(model.at(0xC0C)==0x300);
    CHECK(model.at(cb0)==0x167);
    CHECK(model.at(cb0+4)==0x303);
    CHECK(model.at(cb0+0x30)==0xB5993519);
    CHECK(model.at(cb0+0x38)==0xFF44);
    CHECK((model.at64(cb0+0x20)>>48)==1);
    CHECK((model.at64(cb0+0x28)>>48)==1);
    const uint64_t zeros=model.at64(cb0+0x28)&UINT64_C(0xFFFFFFFFF000);
    CHECK(zeros!=0);
    CHECK(ram.at(zeros));
    for(unsigned i=0;i<GpuPageSize;++i)CHECK(!ram.at(zeros)[i]);
    for(uint64_t va=0;va<GpuNullBytes;va+=GpuPageSize)CHECK(leafOf(0,va)==(zeros|0x60000000000EC3ull));
    CHECK(!leafOf(0,GpuGmemIova));
    CHECK(!leafOf(0,GpuGmemIova+GpuGmemBytes-1));
    CHECK((model.at64(cb0+0x20)>>48)==1);
    /* LPAC after CB0 was enabled: its S2CR went FAULT then translate, in that order; no write ever aborted. */
    std::vector<uint32_t> slot3;
    for(auto &w:model.s2cr_writes)if(w.first==3)slot3.push_back(w.second);
    CHECK(slot3.size()==2);
    CHECK(slot3[0]==0x20300);
    CHECK(slot3[1]==0x300);
    CHECK(model.aborts==0);
    CHECK(model.violations==0);
    uint32_t readback=0;
    CHECK(smmu.lpacRouted(&readback)==kIOReturnSuccess && readback==0x300);
    smmu.fillStatus(&status);
    CHECK((status.aux[3]>>A830StatusApertureShift)==4);   /* recorded: not run yet (AP0) */
    CHECK(smmu.grantAperture(0)==kIOReturnSuccess && host.apertures==1 && host.aperture_cb==0);
    int64_t x0=-1;
    CHECK(smmu.apertureState(&x0)==1 && !x0);
    smmu.fillStatus(&status);
    CHECK((status.aux[3]>>A830StatusApertureShift)==5);
    CHECK(((status.aux[3]>>32)&0xFFFFFF)==status.smmu_slots);   /* AP1 */
    host.aperture_status=1;host.aperture_x0=-4;
    CHECK(smmu.grantAperture(0)==kIOReturnSuccess && smmu.apertureState(&x0)==2 && x0==-4);   /* recorded, not a failure */
    smmu.fillStatus(&status);
    CHECK((status.aux[3]>>A830StatusApertureShift)==6);   /* AP2 */
    /* Kernel buffers: fixed addresses, CPU views, PTEs of ARCHITECTURE 4.6.3. */
    CHECK(gpu.buffers(buffers)==kIOReturnSuccess);
    auto &space=gpu.space();
    CHECK(space.rangeCount()==GpuBufferCount+2);
    constexpr uint64_t codeAttr=0xEC3,roAttr=0x60000000000E83ull,rwAttr=0x60000000000E03ull;
    auto checkBuffer=[&](unsigned index,uint64_t iova,uint64_t bytes,uint64_t attrs) {
        const auto &b=buffers[index];
        CHECK(b.iova==iova && b.bytes==bytes);
        CHECK(b.physical && b.cpu && b.cpu==ram.at(b.physical));
        for(unsigned off=0;off<bytes;off+=4096) {
            const uint64_t leaf=leafOf(0,iova+off);
            const uint64_t physical=leaf&UINT64_C(0xFFFFFFFFF000);
            CHECK(leaf==(physical|attrs));
            CHECK(ram.at(physical)==static_cast<volatile uint8_t *>(b.cpu)+off);
            if(index<GpuBufferRecord)CHECK(physical==b.physical+off);
        }
    };
    checkBuffer(GpuBufferSqe,0x100000,0x1C000,codeAttr);
    checkBuffer(GpuBufferAqe,0x180000,0x7000,codeAttr);
    checkBuffer(GpuBufferPwrup,0x301000,4096,rwAttr);
    checkBuffer(GpuBufferScratch,0x302000,4096,rwAttr);
    checkBuffer(GpuBufferSmmuInfo,0x304000,4096,roAttr);
    checkBuffer(GpuBufferPostamble,0x305000,4096,roAttr);
    CHECK(!leafOf(0,0x306000));
    for(unsigned i=0;i<GpuRings::Count;++i) {
        checkBuffer(GpuBufferRing+i,0x200000+i*0x8000,0x8000,roAttr);
        checkBuffer(GpuBufferMemptrs+i,0x310000+i*4096,4096,rwAttr);
        // Preemption records span discontiguous physical pages and end before the next record.
        checkBuffer(GpuBufferRecord+i,0x400000+i*0xE00000,0xD38000,rwAttr);
        CHECK(!leafOf(0,0x400000+i*0xE00000+0xD38000));
    }
    CHECK(space.reserveAt(&past,0,4096)==kIOReturnBusy);
    CHECK(space.reserveAt(&past,GpuGmemIova+GpuGmemBytes-4096,4096)==kIOReturnBusy);
    CHECK(space.reserveAt(&past,GpuApertureBytes,4096)==kIOReturnBadArgument);
    CHECK(space.reserveAt(&past,GpuApertureBytes-4096,8192)==kIOReturnBadArgument);
    CHECK(space.reserveAt(&past,UINT64_MAX-4095,4096)==kIOReturnBadArgument);
    CHECK(!past.bytes);
    GpuRange high;
    constexpr uint64_t top=(1ull<<39)-4*4096;
    CHECK(space.reserveAt(&high,top,4*4096)==0);
    CHECK(high.iova==top);
    high.owner=24;
    CHECK(space.fill(&high,page,{ArmSmmu4KRead|ArmSmmu4KWrite,true})==0);
    CHECK(leafOf(0,top)==(page.spans()[0].physical|0x60000000000F47ull));
    CHECK(leafOf(0,top+3*4096)==leafOf(0,top));
    CHECK(space.ownerAt(top+4*4096-1)==24);
    CHECK(space.readable(24,top,4*4096));
    CHECK(!space.readable(25,top,4096));
    CHECK(!space.readable(24,top,4*4096+1));
    CHECK(!space.readable(24,top-1,1));
    CHECK(!space.readable(24,UINT64_MAX,4096));
    model.fault(0,0x8,top,0);
    const unsigned reads=model.reads;
    CHECK(host.fire(710)==1 && host.reads_at_sample==reads);
    host.ring=0;host.completed=host.issued=0;    /* another ring selected before worker drain */
    CHECK(status.smmu_faults==1);
    CHECK(host.notifies==1);
    std::vector<A830SmmuFault> seen;
    CHECK(smmu.drainFaults(fault,&seen)==1);
    CHECK(seen.size()==1);
    CHECK(!seen[0].polled);
    CHECK(seen[0].far==top);
    CHECK(seen[0].cb==0);
    CHECK((seen[0].fsr&0xC00001FE)==8);
    CHECK(seen[0].sampled && seen[0].ring==2);
    CHECK(seen[0].completed==7);
    CHECK(seen[0].issued==9);
    CHECK(host.fence_reads==1);
    /* Its log line: all of FAR, the registers that say what kind of fault it was, at the widest values inside the buffer. */
    {
        char line[A830SmmuFaultLineBytes+8];
        memset(line,'#',sizeof line);
        A830SmmuFaultLine(line,seen[0]);
        CHECK(strstr(line," ring 0x2 completed 0x7 issued 0x9"));
        model.fault(0,0x2,0x1000,0);
        CHECK(host.fire(710)==1 && smmu.drainFaults(fault,&seen)==1);
        A830SmmuFaultLine(line,seen.back());
        CHECK(seen.back().sampled && strstr(line," ring 0x0 completed 0x0 issued 0x0"));
        host.attached=false;
        model.fault(0,0x2,0x1000,0);
        CHECK(host.fire(710)==1 && smmu.drainFaults(fault,&seen)==1);
        A830SmmuFaultLine(line,seen.back());
        CHECK(!seen.back().sampled && !strstr(line," ring"));
        host.attached=true;
        model.fault(2,0x2,0x1000,5);
        CHECK(host.fire(712)==1 && smmu.drainFaults(fault,&seen)==1 && host.fence_reads==3);
        CHECK(seen.back().cb==2 && !seen.back().sampled);
        /* A poll after a storm has no IRQ-time sample even if the fence callback is bound. */
        CHECK(host.fire(710,64)==64 && !host.lines[0].enabled);
        const unsigned samples=host.fence_reads;
        model.fault(0,0x2,0x1000,0);
        smmu.poll();
        CHECK(smmu.drainFaults(fault,&seen)==1 && seen.back().polled && !seen.back().sampled);
        CHECK(host.fence_reads==samples && smmu.restoreIrqs()==1);
        A830SmmuFault one={};
        one.far=0x3E0001000ull;one.fsr=2;one.fsynr0=0x10;one.fsynr1=0x20002;one.sid=0x1000;one.cb=0;
        A830SmmuFaultLine(line,one);
        CHECK(!strcmp(line,"gpu fault cb0 far 0x3e0001000 fsr 0x2 syn 0x10 0x20002 sid 0x1000"));
        one.far=UINT64_MAX;one.fsr=one.fsynr0=one.fsynr1=UINT32_MAX;one.sid=UINT16_MAX;one.cb=255;
        A830SmmuFaultLine(line,one);
        CHECK(!strcmp(line,"gpu fault cb255 far 0xffffffffffffffff fsr 0xffffffff syn 0xffffffff 0xffffffff sid 0xffff") &&
              strlen(line)==90 && line[A830SmmuFaultLineBytes]=='#');
        one.sampled=1;one.ring=255;one.completed=one.issued=UINT32_MAX;
        A830SmmuFaultLine(line,one);
        CHECK(!strcmp(line,"gpu fault cb255 far 0xffffffffffffffff fsr 0xffffffff syn 0xffffffff 0xffffffff sid 0xffff"
              " ring 0xff completed 0xffffffff issued 0xffffffff") && line[A830SmmuFaultLineBytes]=='#');
        one.cb=12;
        A830SmmuFaultLine(line,one);
        CHECK(!strncmp(line,"gpu fault cb12 far ",19));
    }
    const int alive=descriptors_alive;
    model.tlbival.clear();
    space.release(&high);
    CHECK(!high.bytes);
    CHECK(!leafOf(0,top));
    CHECK(!space.ownerAt(top));
    CHECK(model.tlbival.size()==4);
    for(size_t i=0;i<4;++i)CHECK(model.tlbival[i]==(uint64_t(1)<<48|((top>>12)+i)));
    const unsigned release=unsigned(GpuCut::Release);
    for(const auto &[pages,bucket]:{std::pair{16,0},{17,1},{64,1},{65,2},{128,2},{129,3},{256,3},{257,4}}) {
        GpuRange edge;
        CHECK(!space.reserve(&edge,pages*4096));
        CHECK(!space.fill(&edge,page,{ArmSmmu4KRead,false}));
        const auto prior=space.tlbStats();
        space.release(&edge);
        const auto after=space.tlbStats();
        CHECK(after.writes==prior.writes+pages && after.asids==prior.asids && after.syncs==prior.syncs+1);
        for(int i=0;i<6;++i) {
            const auto &a=prior.origins[release].spans[i],&b=after.origins[release].spans[i];
            CHECK(b.cuts==a.cuts+(i==bucket) && b.transactions==a.transactions+(i==bucket));
            CHECK(b.ticks==a.ticks+750*(i==bucket));
        }
    }
    const auto writes=model.tlbival.size();
    const auto before=space.tlbStats();
    GpuRange big;
    CHECK(space.reserve(&big,512*4096)==0);
    CHECK(space.fill(&big,page,{ArmSmmu4KRead,false})==0);
    const unsigned range_reads=model.reads;
    model.tlb_busy=7;
    space.release(&big);
    const auto range=space.tlbStats();
    CHECK(range.origins[release].spans[4].cuts==before.origins[release].spans[4].cuts+1 && range.ticks==before.ticks+750);
    CHECK(range.ranges==before.ranges+1 && range.asids==before.asids && range.writes==before.writes+512);
    CHECK(range.syncs==before.syncs+1 && range.retries==before.retries+7 && range.maxRetries==7);
    CHECK(model.tlbival.size()==writes+512 && model.reads==range_reads+8);
    model.tlb_busy=2;
    CHECK(space.reserve(&big,513*4096)==0);
    CHECK(big.iova==GpuPoolStart);
    CHECK(space.fill(&big,page,{ArmSmmu4KRead,false})==0);
    CHECK(leafOf(0,big.iova+0x200000)==(page.spans()[0].physical|0x60000000000EC3ull));
    const uint32_t asids=model.tlbiasid;
    space.release(&big);
    CHECK(model.tlbiasid==asids+1);
    const auto full=space.tlbStats();
    CHECK(full.origins[release].spans[5].transactions==range.origins[release].spans[5].transactions+1 && full.ticks==range.ticks+750);
    CHECK(full.ranges==range.ranges && full.asids==range.asids+1 && full.writes==range.writes);
    CHECK(full.syncs==range.syncs+1 && full.retries==range.retries+2 && full.maxRetries==7);
    CHECK(model.last_tlbiasid==1);
    CHECK(!space.dead());

    /* A release while CX is off must leave the TLB alone until the first wake, then invalidate exactly once. */
    bool awake=false;
    gpu.setPower({&awake,[](void *p) {return *static_cast<bool *>(p);},[](void *) {},
                    [](void *p) {return !*static_cast<bool *>(p);}});
    GpuRange sleeper;
    CHECK(space.reserve(&sleeper,4096)==0);
    CHECK(space.map(&sleeper,page,{ArmSmmu4KRead,false})==0);
    const uint32_t syncs=model.tlbsync;
    space.release(&sleeper);
    const auto deferred=space.tlbStats();
    CHECK(deferred.origins[release].spans[0].cuts==full.origins[release].spans[0].cuts+1 && deferred.ticks==full.ticks);
    CHECK(deferred.notReady==full.notReady+1 && deferred.settled==full.settled && deferred.syncs==full.syncs);
    CHECK(!leafOf(0,GpuPoolStart));
    CHECK(model.tlbsync==syncs);
    awake=true;
    space.settle();
    CHECK(model.tlbsync==syncs+1);
    CHECK(model.last_tlbiasid==1);
    space.settle();
    CHECK(model.tlbsync==syncs+1);
    const auto resumed=space.tlbStats();
    CHECK(resumed.ticks==full.ticks+750 && resumed.origins[release].spans[0].ticks==full.origins[release].spans[0].ticks);
    CHECK(resumed.origins[release].spans[0].transactions==full.origins[release].spans[0].transactions);
    CHECK(resumed.settled==full.settled+1 && resumed.notReady==deferred.notReady);
    CHECK(resumed.asids==full.asids+1 && resumed.syncs==full.syncs+1 && resumed.retries==full.retries+2);
    gpu.setPower({});
    CHECK(space.rangeCount()==GpuBufferCount+2);
    CHECK(!space.dead());
    CHECK(descriptors_alive==alive);

    gmuSpace->release(&code);
    gmuSpace->release(&hfi);
    CHECK(!gmuSpace->rangeCount());
    CHECK(!gmuSpace->dead());
    CHECK(!leafOf(2,0x4000));
    CHECK(!leafOf(2,0x60008000));

    /* A failed invalidation stops the affected address space and takes both GPU streams off the context bank. */
    GpuRange poison;
    CHECK(space.reserve(&poison,4096)==0);
    CHECK(space.map(&poison,page,{ArmSmmu4KRead,false})==0);
    model.tlb_stuck=true;
    space.unmap(&poison);
    const auto failed=space.tlbStats();
    CHECK(failed.origins[unsigned(GpuCut::Unmap)].spans[0].cuts==resumed.origins[unsigned(GpuCut::Unmap)].spans[0].cuts+1);
    CHECK(failed.ticks==resumed.ticks+750);
    CHECK(failed.syncs==resumed.syncs+1 && failed.ranges==resumed.ranges+1 && failed.writes==resumed.writes+1);
    CHECK(failed.maxRetries>7 && failed.retries==resumed.retries+failed.maxRetries && failed.settled==resumed.settled);
    CHECK(space.dead());
    CHECK(!poison.mapped);
    CHECK(space.map(&poison,page,{ArmSmmu4KRead,false})==kIOReturnNotReady);
    CHECK(model.at(0xC00)==0x20300);
    CHECK(model.at(0xC0C)==0x20300);
    CHECK(model.at(0xC04)==0x302);
    CHECK(!gmuSpace->dead());
    CHECK(!model.aborts);
    CHECK(!model.violations);
    space.release(&poison);
    page.release();
    ++cases;
}

int main()
{
    surveyCases();
    globalAndResetCases();
    stormAndPollCases();
    tlbCases();
    readbackCases();
    restoreCases();
    sequenceCases();
    mmioCases();
    takeOverCases();
    std::printf("PASS: A830 GPU and GMU SMMU survey, takeover, TLB, readback, interrupts and CX restore (%u groups)\n",cases);
}
