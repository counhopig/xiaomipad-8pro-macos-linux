/* SPDX-License-Identifier: MIT */
#include "GpuRig.h"
#include <chrono>

// Captured on b1be2e28 with the rig's ring 0 and 1 mappings. Keep even parity bits literal.
static void golden(Rig &rig,unsigned on,uint32_t at,uint32_t previous,uint32_t seq,bool reset,bool nop)
{
    const uint32_t br=on?0x311004:0x310004,bv=br+8,record=on?0x1200000:0x400000;
    std::vector<uint32_t> expected={0x70970001,0x80000001};
    const auto add=[&](std::initializer_list<uint32_t> words) {expected.insert(expected.end(),words);};
    if(reset)add({0x70940004,0,br,0,previous,0x70970001,0x80000003,0x701f0001,15,0x70970001,0x80000003,
        0x70460001,0x26,0x70970001,0x80000001,0x48044901,1,0x4805e801,1,0x70460001,0x31,0x70bc8006,3,0x19f,0,1,1,0});
    add({0x70d6800c,0,0,0,1,record,0,3,0,0,4,0,0,0x70d58003,0x305000,0,0x30000b,
        0x70460001,0x32,0x70460001,0x33,0x70268000,0x70970001,3,0x70e50001,0x101});
    if(on)add({0x70e50001,13});
    if(nop)add({0x70100001,0});
    else {
        add({0x70bf8003,0x34567890,0x12,7,0x70bf8003,0x33221100,0x44,9});
        if(on)add({0x70e50001,14,0x70970001,0x80000001,0x70970001,3,0x70e50001,13});
        add({0x70bf8003,0x65432120,0x87,11});
    }
    if(on)add({0x70e50001,14});
    add({0x48082c01,seq,0x70970001,1,0x70460001,0x18,0x70460001,0x19,0x70970001,2,
        0x70460004,0x08000031,bv,0,seq,0x70970001,1,0x70940004,0,bv,0,seq,0x70460004,0x88000031,br,0,seq,
        0x70970001,3,0x70e50001,0x100,0x706b0004,0,0,1,0});
    auto &ring=rig.rings[on];
    const auto *words=reinterpret_cast<const uint32_t *>(rig.cpu(ring.ringIova()));
    for(uint32_t word:expected) {
        CHECK(words[at]==word);
        at=(at+1)%(GpuRingBytes/4);
    }
    CHECK(ring.writeIndex()==at);
}

static void frames(unsigned on)
{
    Rig rig;
    auto &rings=rig.rings;
    auto &ring=rings[on];
    const GpuIb ibs[]={{0x1234567890,7,GpuIbBegins},{0x4433221100,9,0},{0x8765432120,11,GpuIbBegins}};
    uint32_t seq=0;
    const auto put=[&](unsigned context,bool reset,bool nop=false,IOReturn status=kIOReturnSuccess) {
        const uint32_t at=ring.writeIndex(),prev=ring.lastSubmitted();
        CHECK(rings.submit(on,context,ibs,nop?0:3,&seq)==status);
        CHECK(seq==(prev==UINT32_MAX?1:prev+1));
        golden(rig,on,at,prev,seq,reset,nop);
    };
    const auto check=[&](unsigned jobs,unsigned resets,unsigned nops,unsigned adjacent) {
        const auto stats=rings.diagnostics();
        const auto &f=stats.frames[on];
        CHECK(f.published==jobs && f.resets==resets && f.nops==nops);
        CHECK(f.ibs==3*(jobs-nops) && f.separators==(on?jobs-nops:0));
        CHECK(f.sameContextOutstandingAtEnqueue==adjacent);
        CHECK(!stats.frames[1-on].published);
    };
    check(0,0,0,0);
    put(1,true);check(1,1,0,0);
    put(1,false);check(2,1,0,1);
    put(2,true);check(3,2,0,1);
    put(2,false,true);check(4,2,1,1);
    put(2,false);check(5,2,1,1);
    auto *shadow=reinterpret_cast<uint32_t *>(rig.cpu(ring.memptrsIova()));
    shadow[1]=seq;
    put(2,false);check(6,2,1,1);

    // Fill to 16 words before wrap with a raw stream. Leave one word too little for the reset.
    constexpr unsigned size=GpuRingBytes/4;
    std::vector<uint32_t> fill(size);
    CHECK(!ring.submitRaw(fill.data(),size-16-ring.writeIndex(),&seq) && seq==size-16);
    shadow[0]=(on?116:104)+8-16-1;
    CHECK(rings.submit(on,3,ibs,3,&seq)==kIOReturnBusy && !seq && ring.writeIndex()==size-16);
    CHECK(ring.submitFramed(fill.data(),size,&seq,{3,0})==kIOReturnNoResources && !seq);
    check(6,2,1,1);
    ++shadow[0];
    put(3,true);check(7,3,1,1);
    shadow[0]=ring.writeIndex();
    CHECK(!ring.submit(fill.data(),1,&seq));
    put(3,false);check(8,3,1,1);

    ring.seedIssuedForTest(UINT32_MAX);
    rig.restart();
    rig.drop_reg=A8XX_CP_RB_WPTR;
    rig.drops=~0u;
    // Only the current ring writes WPTR.
    put(3,true,false,on?kIOReturnSuccess:kIOReturnTimeout);
    CHECK(seq==1);check(9,4,1,1);
    rig.drops=0;
    rig.restart();
    put(3,true);check(10,5,1,1);
}

static void contention()
{
    HostSetTime(1000000000);
    Rig rig;
    auto &rings=rig.rings;
    const auto put=[&](unsigned on) {
        uint32_t seq;
        CHECK(!rings.submit(on,1,nullptr,0,&seq));
    };
    const auto check=[&](unsigned episodes,unsigned out,unsigned back,unsigned busy,unsigned idle,unsigned turns,
                         uint64_t wait,uint64_t arrival) {
        const auto s=rings.diagnostics();
        CHECK(s.contentions==episodes && s.desktopToApp==out && s.appToDesktop==back);
        CHECK(s.busyDepartures==busy && s.idleDepartures==idle && s.protectedTurns==turns);
        CHECK(s.maxWaitNs==wait && s.maxSwitchNs==arrival);
    };
    put(0);put(0);put(1);put(1);
    HostAdvance(5999999);
    rings.look();
    check(1,0,0,0,0,0,0,0);
    HostAdvance(1);
    rings.look();
    check(1,1,0,1,0,0,6000000,0);
    CHECK(rig.step() && rig.step()); // Desktop fence, then yield and first application fence.
    rings.look();
    check(1,1,0,1,0,1,6000000,200000);
    HostAdvance(1999999);
    rings.look();
    check(1,1,0,1,0,1,6000000,200000);
    HostAdvance(1);
    rings.look();
    check(1,1,1,2,0,1,6000000,200000);
    rig.run();
    check(2,2,1,2,1,1,6000000,200000);
    put(0);
    rig.run();
    check(2,2,2,2,2,1,6000000,200000);
    rig.restart();
    check(2,2,2,2,2,1,6000000,200000);
    char text[8192];
    for(unsigned i=0;i<2;++i) {
        rig.device.describe(text,sizeof text);
        CHECK(std::strstr(text,"ring 1: framed 2 resets 1 IBs 0 separators 0 NOPs 2 same-context outstanding at enqueue 0"));
        CHECK(std::strstr(text,"contentions 2 requests desktop->app 2 app->desktop 2 departures busy 2 idle 2 protected turns 1 "
            "max contention->request 6000000 ns request->arrival 200000 ns"));
    }
    // Delay the look until the desktop has drained. The request ends contention without granting protection.
    put(0);put(1);
    HostAdvance(101000000);
    CHECK(rig.step());
    rings.look();
    check(3,3,2,2,3,1,101100000,200000);
    rig.run();
    check(3,3,2,2,3,1,101100000,200000);
    put(2); // App to app adds a departure only.
    rig.run();
    check(3,3,2,2,4,1,101100000,200000);
    HostSetTime(0);
}

static void interruptedWait()
{
    HostSetTime(1000000000);
    Rig rig;
    auto &rings=rig.rings;
    const auto put=[&](unsigned on) {
        uint32_t seq;
        CHECK(!rings.submit(on,1,nullptr,0,&seq));
    };
    // Desktop drains at 5.1 ms. The app arrives unprotected with another job pending.
    put(0);put(1);put(1);
    HostAdvance(5000000);
    CHECK(rig.step());
    rings.look();
    CHECK(rings.diagnostics().desktopToApp==1 && rings.diagnostics().maxWaitNs==5100000);
    CHECK(rig.step());
    rings.look();
    CHECK(rings.current()==1 && !rings.diagnostics().protectedTurns);
    put(0);put(0);put(0);
    CHECK(rings.diagnostics().appToDesktop==1 && rig.step());
    rings.look();
    CHECK(rings.current()==0 && rings.diagnostics().contentions==2);

    // The old alarm fires 0.7 ms into a fresh wait. Only the new deadline should trigger a switch.
    HostAdvance(700000);
    CHECK(HostRunCalls(false));
    HostAdvance(5299999);
    rings.look();
    CHECK(rings.diagnostics().desktopToApp==1);
    HostAdvance(1);
    CHECK(HostRunCalls(false));
    CHECK(rings.diagnostics().desktopToApp==2);
    HostAdvance(3000000);
    rings.look();
    CHECK(rings.current()==0 && rings.diagnostics().desktopToApp==2 && !rings.diagnostics().protectedTurns);
    CHECK(rig.step());
    CHECK(rings.diagnostics().appToDesktop==1 && rings.diagnostics().protectedTurns==1);
    // Miss the app fence IRQ. The next look should surrender the turn well before 2 ms.
    HostAdvance(500000);
    rings.look();
    const auto s=rings.diagnostics();
    CHECK(s.maxSwitchNs==3100000 && s.protectedTurns==1 && s.appToDesktop==2);
    rig.run();
    CHECK(!rig.onRing() && !rings.failed());
    HostSetTime(0);
}

int main()
{
    {
        Rig rig;
        Client a(rig);
        A830Rings &rings=rig.rings;
        const auto put=[&](unsigned on,uint32_t tag) {
            uint32_t seq=0;
            const GpuIb ib=a.ib(tag);
            return rings.submit(on,1,&ib,1,&seq);
        };
        // Recovery copies the last issued fence to memptrs. The next submission skips zero.
        rings[0].seedIssuedForTest(UINT32_MAX);
        rig.restart();
        CHECK(rings.completed(0)==UINT32_MAX && rings[0].lastSubmitted()==UINT32_MAX);
        const auto before=rings[0].wptrStats();
        CHECK(!HostLastExact());
        rig.drop_reg=A8XX_CP_RB_WPTR;
        rig.drops=2;
        CHECK(!put(A830Rings::Desktop,50));
        CHECK(rings[0].lastSubmitted()==1);
        CHECK(HostLastExact());
        rig.run();
        const auto after=rings[0].wptrStats();
        CHECK(after.writes==before.writes+1 && after.retries==before.retries+2);
        CHECK(after.dropped==before.dropped+1 && !rings.failed());
        CHECK(rig.ran==std::vector<uint32_t>{50});

        // Freeze only the submitting thread in GpuBlock. An IRQ look and a stop
        // must be able to take the spinlock without completing the dropped write.
        rig.drops=1;
        IOReturn status=kIOReturnSuccess;
        std::thread submitter([&] {
            HostSetTime(1000000000);
            status=put(0,51);
            HostSetTime(0);
        });
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!HostWaiting(&rings,true) && std::chrono::steady_clock::now()<until)std::this_thread::yield();
        const bool waiting=HostWaiting(&rings,true);
        CHECK(waiting);
        if(waiting) {
            const auto count=rig.writes.size();
            rings.look();
            CHECK(rig.writes.size()==count);
            rings.stop();
            rig.recover(false);
        }
        const auto count=waiting?rig.writes.size():0;
        HostAbort(submitter.get_id());
        submitter.join();
        CHECK(status==kIOReturnIOError && rig.writes.size()==count);
        CHECK(!put(0,52));
        rig.run();
        CHECK(rig.ran.back()==52 && !rings.failed());
        rig.drops=~0u;
        const auto attempts=rig.writes.size();
        CHECK(put(0,53)==kIOReturnTimeout && rings.failed());
        CHECK(rig.writes.size()-attempts==NativeAdrenoRingWptrRetries);
        rig.drops=0;
        rig.recover(false);
        CHECK(!put(0,54));
        rig.run();
        CHECK(rig.ran.back()==54 && !rings.failed() && rig.faults.empty());
    }
    frames(0);frames(1);contention();interruptedWait();
    HostShutdown();
    return failures!=0;
}
