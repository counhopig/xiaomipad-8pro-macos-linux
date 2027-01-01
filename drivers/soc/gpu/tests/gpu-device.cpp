/* SPDX-License-Identifier: MIT */
/* What a program may rely on (Sm8750Gpu/gpu_abi.h), against a modelled SMMU and CP. */
#include "GpuRig.h"
#include "GpuFrame.h"
#include "A830PowerFakes.h"
#include "A830Clock.h"
#include "AdrenoPM4.h"
#include <atomic>
#include <list>
#include <thread>

using Tags=std::vector<uint32_t>;
static uint64_t now() {return GpuNow();}

/* Charge simulated execution, independent of how long the host leaves this thread off CPU. */
struct GpuTime {
    GpuTime() {HostSetTime(1000000000);}
    ~GpuTime() {HostSetTime(0);}
};

static void memory()
{
    Rig rig(UINT64_C(64)<<20);
    Client a(rig);
    const GpuBoCreated cached=a.bo(5000),combined=a.bo(Page,0),hidden=a.bo(Page,GpuBoNoCpu|GpuBoGpuReadOnly);
    CHECK(cached.bytes==2*Page && cached.cpu && combined.cpu && !hidden.cpu);
    /* The GPU sees what the CPU wrote, over every page. */
    auto *bytes=reinterpret_cast<uint8_t *>(cached.cpu);
    CHECK(!bytes[0] && !bytes[2*Page-1]);
    bytes[Page+7]=0x5a;
    const uint8_t *seen=rig.cpu(cached.iova+Page+7,true);
    CHECK(seen && *seen==0x5a);
    CHECK(rig.reach(hidden.iova) && !rig.cpu(cached.iova+2*Page));
    Rig::current()=&rig;
    CHECK(!a.wait({{a.event(3).handle,3}},0));
    /* Read only holds for the GPU. */
    Client b(rig,"other");
    GpuBoCreated fresh=b.bo(Page,GpuBoGpuReadOnly);
    CHECK(!rig.cpu(fresh.iova,true) && rig.cpu(fresh.iova));
    /* No object crosses a 4 GiB line, and different programs' objects never overlap. */
    std::vector<GpuBoCreated> all;
    for(int i=0;i<40;++i) {
        GpuBoCreated large{};
        CHECK(!(i&1?a:b).create(&large,{0,UINT64_C(300)<<20,GpuBoNew,GpuBoUnbacked|GpuBoNoCpu}));
        CHECK(large.iova%0x10000==0 && (large.iova>>32)==((large.iova+large.bytes-1)>>32) && !rig.reach(large.iova));
        for(const auto &o:all)CHECK(large.iova>=o.iova+o.bytes || o.iova>=large.iova+large.bytes);
        all.push_back(large);
    }
}

static void closing()
{
    Rig rig;
    Client a(rig);
    const auto q=a.queue();
    const GpuBoCreated b=a.bo(4*Page);
    const uint64_t physical=rig.reach(b.iova);
    const size_t resident=ram.resident();
    a.submit(q.handle,{{a.ib(1)}});
    CHECK(!rig.device.closeHandle(a.c,b.handle));
    rig.settle();
    CHECK(rig.reach(b.iova)==physical);                /* the job may be using it */
    CHECK(rig.device.closeHandle(a.c,b.handle)==kIOReturnBadArgument);
    rig.run();
    CHECK(!rig.reach(b.iova) && !ram.at(physical) && ram.resident()<resident);
    /* A program that dies in the middle of a job: the same, for everything it had. */
    Client dying(rig,"dying");
    const GpuBoCreated last=dying.bo();
    const uint64_t held=rig.reach(last.iova);
    dying.submit(dying.queue().handle,{{dying.ib(2)}});
    const int pages=rig.pages_done;
    dying.quit();
    CHECK(rig.reach(last.iova)==held && rig.pages_done==pages);
    rig.run();
    CHECK(!rig.reach(last.iova) && !ram.at(held) && rig.pages_done==pages+1 && rig.faults.empty());
}

static void imports()
{
    Rig rig;
    Client a(rig);
    std::strcpy(reinterpret_cast<char *>(a.task.place(0x100000,2*Page)),"first");
    GpuBoCreated b{};
    CHECK(!a.create(&b,{0x100000,2*Page,GpuBoPages,0}));
    CHECK(!b.cpu && !std::strcmp(reinterpret_cast<const char *>(rig.cpu(b.iova)),"first"));
    /* The program maps something else there: the object keeps the pages it was made of. */
    std::strcpy(reinterpret_cast<char *>(a.task.place(0x100000,2*Page)),"second");
    CHECK(!std::strcmp(reinterpret_cast<const char *>(rig.cpu(b.iova)),"first"));
    /* Memory the program may only read is imported for reading. */
    a.task.place(0x200000,Page);
    a.task.at[0x200000]->read_only=true;
    CHECK(!a.create(&b,{0x200000,Page,GpuBoPages,0}) && rig.reach(b.iova));
    Client fresh(rig);
    fresh.task.at[0x300000]=a.task.at[0x200000];
    CHECK(!fresh.create(&b,{0x300000,Page,GpuBoPages,0}) && !rig.reach(b.iova,true));
}

static void smallBudgets()
{
    constexpr uint64_t mib=UINT64_C(1)<<20;
    const auto check=[](uint64_t cap,uint64_t reserve,uint64_t expected) {
        Rig rig(cap,reserve);
        Client app(rig),server(rig,"server",true);
        GpuInfo info;
        rig.device.info(app.c,&info);
        CHECK(info.budget_bytes==expected);
        rig.device.info(server.c,&info);
        CHECK(info.budget_bytes==cap);
    };
    check(2048*mib,1536*mib,0);
    check(1536*mib,1536*mib,0);
    check(1024*mib,1536*mib,0);
    check(3072*mib,1536*mib,0);
    check(3072*mib+1,1536*mib,1);
    check(UINT64_MAX,UINT64_MAX,0);
}

static void budget()
{
    Rig rig(UINT64_C(4)<<20,UINT64_C(1)<<20);
    Client app(rig),server(rig,"server",true);
    GpuInfo info;
    rig.device.info(app.c,&info);
    CHECK(info.budget_bytes==UINT64_C(2)<<20);         /* and can have more while others have less */
    rig.device.info(server.c,&info);
    CHECK(info.budget_bytes==UINT64_C(4)<<20);
    server.bo(UINT64_C(1)<<19);                        /* out of its reserve */
    const GpuBoCreated b=app.bo(UINT64_C(3)<<20);
    GpuBoCreated more{};
    CHECK(app.create(&more,{0,Page,GpuBoNew,0})==kIOReturnNoResources && !more.handle);
    CHECK(!server.create(&more,{0,Page,GpuBoNew,0}));  /* the rest is the render server's */
    CHECK(!app.create(&more,{0,UINT64_C(16)<<20,GpuBoNew,GpuBoUnbacked}));   /* an address costs nothing */
    CHECK(!rig.device.closeHandle(app.c,b.handle));    /* not swept yet: the next one finds it */
    CHECK(!app.create(&more,{0,UINT64_C(2)<<20,GpuBoNew,0}));
}

static void purgeable()
{
    Rig rig;
    Client a(rig);
    const auto q=a.queue();
    const GpuBoCreated b=a.bo();
    *reinterpret_cast<uint32_t *>(b.cpu)=7;
    const uint64_t physical=rig.reach(b.iova);
    const auto state=[&](uint64_t handle,uint32_t to) {uint32_t before=99;CHECK(!rig.device.setBoState(a.c,{handle,to,0},&before));rig.settle();return before;};
    a.submit(q.handle,{{a.ib(1)}});
    CHECK(state(b.handle,GpuBoEmpty)==GpuBoKeep && rig.reach(b.iova)==physical);   /* a job is running */
    rig.run();
    CHECK(!rig.reach(b.iova) && !ram.at(physical));
    CHECK(state(b.handle,GpuBoKeep)==GpuBoEmpty && rig.cpu(b.iova) && !*rig.cpu(b.iova));
    *reinterpret_cast<uint32_t *>(b.cpu)=8;
    CHECK(state(b.handle,GpuBoVolatile)==GpuBoKeep && !rig.reach(b.iova));
    CHECK(state(b.handle,GpuBoKeep)==GpuBoVolatile && *rig.cpu(b.iova)==8);
    CHECK(rig.space.tlbStats().origins[unsigned(GpuCut::Purge)].spans[0].cuts==2);
    /* Memoryless: an address, until something needs it. */
    const GpuBoCreated later=a.bo(Page,GpuBoUnbacked|GpuBoNoCpu);
    CHECK(!rig.reach(later.iova) && state(later.handle,GpuBoKeep)==GpuBoEmpty && rig.reach(later.iova));
    uint32_t before;
    const GpuBoCreated pages=(a.task.place(0x100000,Page),[&] {GpuBoCreated p{};CHECK(!a.create(&p,{0x100000,Page,GpuBoPages,0}));return p;}());
    CHECK(rig.device.setBoState(a.c,{pages.handle,GpuBoEmpty,0},&before)==kIOReturnBadArgument);
}

/* A program wants its pages back while the sweeper takes them away: they are paid for again. */
static void purgeRace()
{
    Rig rig;
    Client a(rig);
    const GpuBoCreated b=a.bo(4*Page);
    Pages &pages=*Pages::newest;
    const uint64_t held=rig.device.wiredBytes();
    uint32_t before=0,after=0;
    std::thread program;
    pages.unwired=[&] {
        program=std::thread([&] {CHECK(!rig.device.setBoState(a.c,{b.handle,GpuBoKeep,0},&after));});
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    };
    CHECK(!rig.device.setBoState(a.c,{b.handle,GpuBoVolatile,0},&before));
    rig.settle();
    program.join();
    rig.settle();
    CHECK(rig.reach(b.iova) && rig.device.wiredBytes()==held);
    CHECK(!rig.device.closeHandle(a.c,b.handle));
    rig.settle();
    CHECK(!rig.device.wiredBytes());
}

static void surfaces()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b"),stranger(rig,"stranger");
    IOSurface *s=Rig::surface(7,3*Page,{&a.task,&b.task},Page+0x100);
    const auto &pages=*s->memory->pages;
    const GpuBoCreated in_a=a.import(7),in_b=b.import(7);
    GpuBoCreated refused{};
    CHECK(stranger.create(&refused,{7,0,GpuBoSurface,0})==kIOReturnNotFound);
    CHECK(in_a.iova==in_b.iova && in_a.iova%Page==0x100 && in_a.bytes==3*Page && s->references==2);   /* the driver's and its cache's */
    const auto q=a.queue();
    a.submit(q.handle,{{a.ib(1)},{{in_a.handle,GpuSurfaceWrite,0}}});
    rig.settle();
    CHECK(pages.wired==1 && ram.at(rig.reach(in_a.iova,true))==pages.bytes+Page+0x100);
    CHECK(!rig.reach(in_a.iova+4*Page));
    rig.device.faulted(in_a.iova);
    CHECK(rig.lines.size()==1 && rig.lines.back().ends_with("a surface's[0]"));
    for(int i=0;i<4;++i) {rig.device.tick();rig.settle();}
    CHECK(pages.wired==1);
    rig.run();
    for(int i=0;i<3;++i) {rig.device.tick();rig.settle();}
    CHECK(!pages.wired && !rig.reach(in_a.iova) && rig.device.wiredBytes()==Page);
    /* Diagnostics sample faults 1, 10, 100. A cold surface still owns its reserved range. */
    for(int i=2;i<=10;++i)rig.device.faulted(in_a.iova);
    CHECK(rig.lines.size()==2 && rig.lines.back().ends_with("a surface's, which no job named[0]"));
    b.submit(b.queue().handle,{{b.ib(2)},{{in_b.handle,GpuSurfaceRead,0}}});
    rig.settle();
    CHECK(pages.wired==1 && rig.reach(in_b.iova));
    /* The owner empties it while the GPU holds it: the pages go once it lets go. */
    IOOptionBits before;
    s->memory->setPurgeable(kIOMemoryPurgeableEmpty,&before);
    rig.run();
    CHECK(pages.physical[1]);
    for(int i=0;i<3;++i) {rig.device.tick();rig.settle();}
    CHECK(!pages.physical[1]);
    CHECK(!rig.device.closeHandle(a.c,in_a.handle));
    rig.settle();
    CHECK(s->references==2);
    b.quit();
    CHECK(s->references==0);
    for(int i=11;i<=100;++i)rig.device.faulted(in_a.iova);
    CHECK(rig.lines.size()==3 && rig.lines.back().ends_with("nobody's[0]"));
}

static void arrivalPhases()
{
    GpuTime time;
    Rig rig(2*Page);
    Client server(rig,"server",true),app(rig);
    Pages &first=*Rig::surface(7,Page,{&server.task})->memory->pages;
    Pages &second=*Rig::surface(8,2*Page,{&app.task})->memory->pages;
    const auto s=server.import(7);
    app.import(8);
    first.preparing=[&] {
        HostAdvance(5000000);
        CHECK(!rig.device.closeHandle(server.c,s.handle));
    };
    /* The second charge must sweep the closed first surface to fit. */
    first.unwired=[] {HostAdvance(3000);};
    HostAdvance(1000);
    rig.settle();
    CHECK(second.wired);
    char text[4096];
    for(unsigned i=0;i<2;++i) {
        CHECK(rig.device.describe(text,sizeof text)<sizeof text-1);
        CHECK(strstr(text,"arrival ns total/max: queue 5002000/5001000 charge 3000/3000 wire 5000000/5000000 map 0/0 scan 0/0"));
        CHECK(strstr(text,"pins first 2 rewired 0 render asks 1 cold jobs 0 failed 0 skipped 0"));
        CHECK(strstr(text,"TLB release removed 1 gap pages 0 1/1/0"));
        CHECK(strstr(text,"TLB ranges 1 ASIDs 0 TLBIVAL 1 TLBSYNC 1 retries 0 max 0 NotReady 0 settled 0"));
    }
    char tiny[3]={'x','x','x'};
    CHECK(!rig.device.describe(tiny,0) && tiny[0]=='x');
    CHECK(rig.device.describe(tiny,2)==1 && !tiny[1] && tiny[2]=='x');
}

/* No program waits while a surface's pages come and go: its jobs do. */
static void surfacePages()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b");
    Pages &pages=*Rig::surface(7,3*Page,{&a.task})->memory->pages;
    pages.contiguous=true;
    const GpuBoCreated s=a.import(7);
    const auto q=a.queue(),theirs=b.queue();
    const std::vector<GpuSurfaceUse> uses={{s.handle,GpuSurfaceWrite,0}};
    a.submit(q.handle,{{a.ib(1)},uses});
    CHECK(!pages.wired && !rig.onRing());
    b.submit(theirs.handle,{{b.ib(2)}});
    CHECK(rig.onRing()==1);
    rig.run();
    CHECK((rig.ran==Tags{2,1}));
    for(uint64_t at=0;at<3*Page;at+=Page)CHECK(ram.at(rig.reach(s.iova+at))==pages.bytes+at);
    CHECK(!rig.reach(s.iova+3*Page));
    /* A job that comes while the sweeper gives the pages back gets them again. */
    pages.unwired=[&] {a.submit(q.handle,{{a.ib(3)},uses});CHECK(!rig.onRing());};
    for(int i=0;i<3;++i) {rig.device.tick();rig.settle();}
    CHECK(rig.space.tlbStats().origins[unsigned(GpuCut::Evict)].removed==3);
    CHECK(!pages.unwired && pages.wired==1 && rig.onRing()==1);
    rig.run();
    CHECK((rig.ran==Tags{2,1,3}) && !a.slot(q.fault_slot));
    for(int i=0;i<3;++i) {rig.device.tick();rig.settle();}
    CHECK(!pages.wired);
    /* Pages that cannot be had fail the jobs that need them and nothing else. */
    Pages &others=*Rig::surface(8,Page,{&a.task})->memory->pages;
    const auto other=a.import(8);
    rig.settle();
    for(int i=0;i<3;++i) {rig.device.tick();rig.settle();}
    pages.refused=true;
    a.submit(q.handle,{{a.ib(4)},{uses[0],{other.handle,GpuSurfaceRead,0}}});
    CHECK(!pages.wired && !others.wired);
    a.submit(q.handle,{{a.ib(5)}});
    rig.run();
    CHECK((rig.ran==Tags{2,1,3,5}) && a.slot(q.fault_slot)==3 && a.slot(q.value_slot)==4 && rig.lines.size()==1);
    char text[4096];
    rig.device.describe(text,sizeof text);
    CHECK(strstr(text,"pins first 2 rewired 2 render asks 0 cold jobs 3 failed 1 skipped 1"));
    /* These phases do not advance the manual clock. Check the running clock with real pending jobs. */
    const char *map=strstr(text," map ");
    unsigned long long total=0,peak=0,scan=0,longest=0;
    CHECK(map && std::sscanf(map," map %llu/%llu scan %llu/%llu",&total,&peak,&scan,&longest)==4);
    CHECK(total>=peak && peak && scan>=longest && longest);
    pages.refused=false;
    a.submit(q.handle,{{a.ib(6)},uses});
    rig.run();
    CHECK(rig.ran.back()==6 && a.slot(q.fault_slot)==3);
    rig.device.describe(text,sizeof text);
    CHECK(strstr(text,"pins first 2 rewired 3 render asks 0 cold jobs 4 failed 1 skipped 1"));
    /* The program goes before they came. */
    for(int i=0;i<3;++i) {rig.device.tick();rig.settle();}
    a.submit(q.handle,{{a.ib(7)},uses});
    a.quit();
    rig.run();
    CHECK(rig.ran.back()==6 && !pages.wired && !Rig::surfaces()[7]->references);
}

static void order()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b");
    const auto q=a.queue(),other=a.queue(),theirs=b.queue();
    const auto gate=a.event(),done=a.event();
    /* A wait for a value nobody promised yet holds its queue and nobody else's. */
    CHECK(a.submit(q.handle,{{a.ib(1)},{},{{gate.handle,5}},{{done.handle,3}}})==1);
    CHECK(a.submit(q.handle,{{a.ib(2),a.ib(3)}})==2);
    a.submit(other.handle,{{a.ib(10)},{},{{done.handle,3}}});
    b.submit(theirs.handle,{{b.ib(20)}});
    rig.run();
    CHECK(rig.ran==Tags{20} && !a.slot(q.value_slot) && b.slot(theirs.value_slot)==1);
    CHECK(!rig.device.signal(a.c,{gate.handle,4}));
    rig.run();
    CHECK(rig.ran.size()==1);
    CHECK(!rig.device.signal(a.c,{gate.handle,6}));
    /* What waits for work already on the ring follows it there, one job of all that do. */
    CHECK(rig.onRing()==2);
    rig.run();
    CHECK((rig.ran.size()==5 && rig.ran[1]==1));
    CHECK(std::find(rig.ran.begin(),rig.ran.end(),10u)>std::find(rig.ran.begin(),rig.ran.end(),1u));
    CHECK(std::find(rig.ran.begin(),rig.ran.end(),3u)==std::find(rig.ran.begin(),rig.ran.end(),2u)+1);
    CHECK(a.slot(q.value_slot)==2 && a.slot(done.value_slot)==3 && a.slot(gate.value_slot)==6 && !a.slot(q.fault_slot));
    /* A job without commands is a point in the queue. */
    CHECK(a.submit(q.handle,{{},{},{{theirs.value_slot?gate.handle:gate.handle,6}},{{done.handle,9}}})==3);
    rig.run();
    CHECK(a.slot(q.value_slot)==3 && a.slot(done.value_slot)==9);
    /* An event never goes back. */
    CHECK(!rig.device.signal(a.c,{done.handle,2}) && a.slot(done.value_slot)==9);
}

static void surfaceOrder()
{
    Rig rig;
    Client app(rig,"app"),server(rig,"server"),camera(rig,"camera");
    Rig::surface(1,Page,{&app.task,&server.task,&camera.task});
    Rig::surface(2,Page,{&app.task,&server.task});
    const auto app1=app.import(1),server1=server.import(1),camera1=camera.import(1),app2=app.import(2),server2=server.import(2);
    const auto aq=app.queue(),other=app.queue(),sq=server.queue(),cq=camera.queue();
    const auto gate=app.event();
    /* Two jobs of one queue go on the ring, no more: the writer has its place in the line and waits there. */
    for(uint32_t i=0;i<2;++i)app.submit(aq.handle,{{app.ib(10+i)}});
    app.submit(aq.handle,{{app.ib(1)},{{app1.handle,GpuSurfaceWrite,0}},{},{{gate.handle,1}}});
    /* The reader was submitted after the writer, by another program: it runs after it, however long that takes. */
    server.submit(sq.handle,{{server.ib(2)},{{server1.handle,GpuSurfaceRead,0},{server2.handle,GpuSurfaceWrite,0}}});
    camera.submit(cq.handle,{{camera.ib(3)}});
    rig.settle();
    CHECK(rig.onRing()==3);
    /* The display waits for its surface's writes and nobody else's. */
    GpuRun run{};
    CHECK(rig.device.waitSurface(Rig::surfaces()[2].get(),now()+1000000,&run)==kIOReturnTimeout);
    CHECK(HostLastExact());
    // Stopping the copy thread during a wake must leave no waiter and no completed frame.
    GpuFrameWake stop{now(),nullptr,[](void *,uint64_t,unsigned) -> uint64_t {return 0;}};
    CHECK(rig.device.waitSurface(Rig::surfaces()[2].get(),UINT64_MAX,&run,&stop)==kIOReturnTimeout);
    CHECK(!stop.next && !run.done && !server.c->first->queue->waiting);
    int unknown = 0;
    CHECK(!rig.device.waitSurface(&unknown,now(),&run) && !run.done);
    while(rig.onRing())if(!rig.step())rig.rings.look();   /* the writer comes once its ring has room, the reader after it */
    const uint64_t before=now();
    rig.interrupt();
    CHECK(rig.onRing()==1 && !app.slot(gate.value_slot));
    CHECK(rig.step());
    rig.interrupt();
    const uint64_t between=now();
    rig.run();
    CHECK((rig.ran==Tags{10,11,3,1,2}));
    CHECK(!rig.device.waitSurface(Rig::surfaces()[2].get(),now(),&run) && run.seq);
    CHECK(run.since>=before && run.since<=between && run.done>=between && run.done<=now());
    GpuRun first=run;
    CHECK(!rig.device.waitSurface(Rig::surfaces()[1].get(),now(),&run) && run.seq==first.seq);
    /* Readers do not hold a later writer up, nor each other. */
    server.submit(sq.handle,{{server.ib(4)},{{server1.handle,GpuSurfaceRead,0}},{{server.event().handle,1}}});
    camera.submit(cq.handle,{{camera.ib(5)},{{camera1.handle,GpuSurfaceRead,0}}});
    app.submit(other.handle,{{app.ib(6)},{{app2.handle,GpuSurfaceRead,0},{app1.handle,GpuSurfaceWrite,0}}});
    rig.run();
    CHECK((rig.ran==Tags{10,11,3,1,2,5,6}));
}

/* A job that waits for what nobody promised holds nobody up, whatever it writes. */
static void promises()
{
    Rig rig;
    const auto settled=[&](uint32_t id,uint64_t deadline=0) {
        GpuRun run{};
        return rig.device.waitSurface(Rig::surfaces()[id].get(),deadline?deadline:now(),&run)==kIOReturnSuccess;
    };
    Client app(rig,"app"),server(rig,"server",true);
    Rig::surface(1,Page,{&app.task,&server.task});
    Rig::surface(2,Page,{&app.task,&server.task});
    const auto app1=app.import(1),app2=app.import(2),server1=server.import(1);
    const auto q=app.queue(),other=app.queue(),sq=server.queue();
    const auto gate=app.event(),next=app.event();
    const std::vector<GpuSurfaceUse> writes={{app1.handle,GpuSurfaceWrite,0}};
    app.submit(q.handle,{{app.ib(1)},writes,{{gate.handle,1}}});
    server.submit(sq.handle,{{server.ib(2)},{{server1.handle,GpuSurfaceRead,0}}});
    CHECK(settled(1));
    rig.run();
    CHECK(rig.ran==Tags{2});
    /* Whoever writes the surface and signals comes first: the event says so. */
    app.submit(other.handle,{{app.ib(3)},writes,{},{{gate.handle,1}}});
    CHECK(!settled(1,now()+1000000));
    rig.run();
    CHECK((rig.ran==Tags{2,3,1}) && settled(1));
    /* Nor does what comes behind such a job: in its queue, or by an event of its own. */
    app.submit(q.handle,{{app.ib(4)},writes,{{gate.handle,2}},{{next.handle,1}}});
    app.submit(q.handle,{{app.ib(5)},{{app2.handle,GpuSurfaceWrite,0}}});
    app.submit(other.handle,{{app.ib(6)},writes,{{next.handle,1}}});
    server.submit(sq.handle,{{server.ib(7)},{{server1.handle,GpuSurfaceRead,0}}});
    CHECK(settled(1) && settled(2));
    rig.run();
    CHECK((rig.ran==Tags{2,3,1,7}));
    /* One signal lets them all go, and from then on their writes count. */
    CHECK(!rig.device.signal(app.c,{gate.handle,2}));
    CHECK(!settled(1) && !settled(2));
    server.submit(sq.handle,{{server.ib(8)},{{server1.handle,GpuSurfaceRead,0}}});
    rig.run();
    CHECK((rig.ran==Tags{2,3,1,7,4,6,8,5}));
    /* A program dies with such jobs, and another one waits for their events. */
    GpuTimeline *port=rig.device.copyEvent(app.c,next.handle);
    const auto theirs=server.event(0,port);
    port->release();
    app.submit(q.handle,{{app.ib(9)},writes,{{gate.handle,3}},{{next.handle,2}}});
    app.submit(q.handle,{{app.ib(10)},writes,{{gate.handle,4}},{{next.handle,3}}});
    server.submit(sq.handle,{{server.ib(11)},{},{{theirs.handle,3}}});
    app.quit();
    rig.run();
    CHECK(rig.ran.size()==9 && rig.ran.back()==11 && server.slot(theirs.value_slot)==3);
}

static void zeros()
{
    Rig rig;
    GpuMemory page,two;
    GpuRange range;
    const uint64_t bytes=UINT64_C(1)<<20;
    CHECK(!page.allocate(Page,36,true) && !two.allocate(2*Page,36,true));
    CHECK(!rig.space.reserveAt(&range,0,bytes) && rig.space.fill(&range,two,{ArmSmmu4KRead,false})==kIOReturnBadArgument);
    CHECK(!rig.space.fill(&range,page,{ArmSmmu4KRead,false}));
    for(uint64_t iova=0;iova<bytes;iova+=Page)CHECK(!rig.reach(iova,true) && rig.reach(iova+8)==page.spans()[0].physical+8);
    CHECK(!rig.reach(bytes) && rig.space.fill(&range,page,{ArmSmmu4KRead,false})==kIOReturnBadArgument);
    rig.space.release(&range);
    CHECK(!rig.reach(0) && !rig.space.dead());
}

/* The CPU locks a surface, on a thread of its own. */
class CpuLock {
    std::atomic<bool> held_=false;
    std::thread thread_;
public:
    CpuLock(IOSurface *s,bool writes):thread_([this,s,writes] {s->lockSurface(writes);held_=true;}) {}
    ~CpuLock() {thread_.join();}
    bool waits() const {std::this_thread::sleep_for(std::chrono::milliseconds(20));return !held_;}
};
static void cpuLocks()
{
    Rig rig;
    Client app(rig,"app"),reader(rig,"reader");
    IOSurface *s=Rig::surface(1,Page,{&app.task,&reader.task});
    const auto written=app.import(1),read=reader.import(1);
    const auto aq=app.queue(),rq=reader.queue();
    s->lockSurface(true);
    reader.submit(rq.handle,{{reader.ib(1)},{{read.handle,GpuSurfaceRead,0}}});
    s->lockSurface(false);                             /* nobody writes it */
    rig.run();
    for(uint32_t tag=2;tag<4;++tag) {
        app.submit(aq.handle,{{app.ib(tag)},{{written.handle,GpuSurfaceWrite,0}}});
        CpuLock cpu(s,tag==3);
        CHECK(cpu.waits());
        rig.run();
    }
    CHECK((rig.ran==Tags{1,2,3}));
    s->lockSurface(true);
}

/* A program empties a surface that the GPU wrote and asks for it again: CoreVideo's pools do. */
static void surfacePurge()
{
    Rig rig;
    Client a(rig);
    IOSurface *s=Rig::surface(1,3*Page,{&a.task});
    const auto image=a.import(1),again=a.import(1);
    const auto q=a.queue();
    const std::vector<GpuSurfaceUse> writes={{image.handle,GpuSurfaceWrite,0}};
    for(const bool wired:{true,false})for(const auto ask:{IOSurface::KeepCurrent,IOSurface::NonVolatile}) {
        a.submit(q.handle,{{a.ib(1)},writes});
        rig.run();
        for(int i=0;!wired && i<3;++i) {rig.device.tick();rig.settle();}
        CHECK(s->setPurgeable(IOSurface::Volatile)==IOSurface::NonVolatile && s->setPurgeable(IOSurface::KeepCurrent)==IOSurface::Volatile);
        s->setPurgeable(IOSurface::Empty);
        CHECK(s->setPurgeable(ask)==IOSurface::Empty);
        s->setPurgeable(IOSurface::NonVolatile);
        CHECK(s->setPurgeable(IOSurface::KeepCurrent)==IOSurface::NonVolatile);
    }
    a.submit(q.handle,{{a.ib(2)},writes});
    {
        CpuLock cpu(s,false);
        CHECK(cpu.waits());
        rig.run();
    }
    CHECK(rig.ran.back()==2 && !rig.device.closeHandle(a.c,again.handle));
    a.quit();
    CHECK(!s->references && s->caches.empty() && !s->current);
}

/* A program does not wait for the work another has on the GPU, nor for all it still has in the line. */
static void fairness()
{
    Rig rig;
    Client heavy(rig,"heavy"),light(rig,"light");
    const auto hq=heavy.queue(),lq=light.queue();
    rig.lasts[100]=60000000;
    for(uint32_t i=0;i<10;++i)heavy.submit(hq.handle,{{heavy.ib(i?100+i:100)}});
    CHECK(rig.onRing()==2 && !rig.step());
    light.submit(lq.handle,{{light.ib(1)}});
    rig.work();
    CHECK(rig.ran.size()==11 && rig.ran[0]==1 && rig.ran[1]==100);

    /* More programs than rings, and each always has more: all of them get one, for nobody keeps his. */
    std::list<Client> clients;
    rig.ran.clear();
    for(uint32_t i=0;i<40;++i)rig.lasts[200+i]=1000000;
    for(uint32_t i=0;i<5;++i) {
        Client &c=clients.emplace_back(rig);
        const auto queue=c.queue();
        for(uint32_t n=0;n<8;++n)c.submit(queue.handle,{{c.ib(200+8*i+n)}});
    }
    rig.work();
    for(uint32_t i=0;i<5;++i)CHECK(std::find(rig.ran.begin(),rig.ran.end(),200+8*i)-rig.ran.begin()<32);   /* all of the others' */
    CHECK(rig.ran.size()==40);

    /* A program's queues take turns on its ring, and none of its jobs interrupts another. */
    const auto other=heavy.queue();
    rig.lasts[300]=30000000;
    rig.ran.clear();
    for(uint32_t i=0;i<8;++i)heavy.submit(hq.handle,{{heavy.ib(300+i)}});
    CHECK(!rig.step());
    heavy.submit(other.handle,{{heavy.ib(400)}});
    CHECK(rig.onRing()==2);
    rig.work();
    CHECK(rig.ran.size()==9 && rig.ran[0]==300 && rig.ran[2]==400);
}

/* Long jobs of several programs share the GPU's time. One that comes back does not make up for the time it did not want, and one that wants
 * little, again and again, pays for the switches it causes. */
static void shares()
{
    GpuTime clock;
    Rig rig;
    Client a(rig,"a"),b(rig,"b"),c(rig,"c");
    const auto aq=a.queue(),bq=b.queue(),cq=c.queue();
    const auto during=[&](uint64_t ms) {const unsigned before=rig.changes;rig.work(ms*1000000);return rig.changes-before;};
    rig.lasts[10]=rig.lasts[20]=100000000;
    rig.lasts[1]=200000000;
    a.submit(aq.handle,{{a.ib(1)}});
    rig.work();                                        /* a alone, for long */
    a.submit(aq.handle,{{a.ib(10)}});
    b.submit(bq.handle,{{b.ib(20)}});
    during(60);
    const uint64_t in_a=rig.rings.used(1),in_b=rig.rings.used(2);
    CHECK(rig.onRing(1)==1 && rig.onRing(2)==1);
    CHECK((in_a>in_b?in_a-in_b:in_b-in_a)<=4*A830Rings::AheadNs);
    rig.work();
    CHECK(rig.ran.size()==3);

    rig.lasts[30]=60000000;
    a.submit(aq.handle,{{a.ib(30)}});
    const unsigned before=rig.changes;
    unsigned small=0;
    rig.settle();
    for(const uint64_t end=now()+UINT64_C(20000000000);rig.onRing(1)+rig.onRing(2)+rig.onRing(3) && now()<end;) {
        if(rig.ran.back()!=30 && c.slot(cq.value_slot)==small)c.submit(cq.handle,{{c.ib(1000+small++)}});
        if(rig.step())rig.interrupt();else rig.settle();
    }
    CHECK(small>=10 && rig.changes-before<=3*(60000000/A830Rings::InterruptNs+8));
}

/* The desktop's jobs go in the middle of everybody's, and never behind one. While it never pauses, the others still get their turns. */
static void desktop()
{
    Rig rig;
    Client server(rig,"server",true);
    const auto sq=server.queue();
    std::list<Client> clients;
    for(uint32_t i=0;i<4;++i) {
        Client &c=clients.emplace_back(rig);
        rig.lasts[100+i]=3000000;
        c.submit(c.queue().handle,{{c.ib(100+i)}});
    }
    CHECK(rig.onRing()==3 && !rig.step());
    server.submit(sq.handle,{{server.ib(1)}});
    server.submit(sq.handle,{{server.ib(2)}});
    CHECK(rig.onRing(A830Rings::Desktop)==2 && rig.step() && rig.step() && (rig.ran==Tags{1,2}));
    rig.interrupt();
    const uint64_t end=now()+UINT64_C(20000000000);
    while(rig.onRing(1)+rig.onRing(2)+rig.onRing(3) && now()<end) {
        while(rig.onRing(A830Rings::Desktop)<2)server.submit(sq.handle,{{server.ib(3)}});
        if(rig.step())rig.interrupt();else rig.settle();
    }
    for(uint32_t i=0;i<4;++i)CHECK(std::count(rig.ran.begin(),rig.ran.end(),100+i)==1);
}

/* Keep three owners runnable while the compositor publishes a job every 120 Hz frame. */
static void desktopBacklog()
{
    GpuTime clock;
    Rig rig;
    Client server(rig,"WindowServer",true);
    const auto queue=server.queue();
    constexpr uint64_t period=1000000000/120;
    const auto frame=[&] {server.submit(queue.handle,{{server.ib(1)}});};
    frame();
    frame();
    uint64_t refill=now()+period;
    HostAdvance(7000000); // Contention begins late in the first frame.
    std::list<Client> apps;
    for(unsigned tag=10;tag<13;++tag) {
        Client &app=apps.emplace_back(rig);
        rig.lasts[tag]=30000000;
        app.submit(app.queue().handle,{{app.ib(tag)}});
    }
    unsigned turns[A830Rings::Count]={};
    for(unsigned n=0;n<6;++n) {
        const uint64_t due=now()+6000000;
        CHECK(now()<refill && refill<due);
        HostAdvance(refill-now());
        frame();
        refill+=period;
        HostAdvance(due-now()-1);
        rig.rings.look();
        CHECK(rig.rings.diagnostics().desktopToApp==n);
        HostAdvance(1);
        rig.settle();
        CHECK(rig.rings.diagnostics().desktopToApp==n+1);
        if(!n)CHECK(rig.step()); // Subsequent desktop turns already stopped at a fence.
        CHECK(!rig.step());
        rig.interrupt();
        const unsigned on=rig.rings.current();
        CHECK(on!=A830Rings::Desktop && ++turns[on]==n/3+1);
        HostAdvance(2000000);
        rig.settle();
        CHECK(rig.rings.diagnostics().appToDesktop==n+1 && rig.step());
        rig.interrupt();
        CHECK(rig.rings.current()==A830Rings::Desktop);
    }
    const auto stats=rig.rings.diagnostics();
    CHECK(stats.maxWaitNs==6000000 && stats.protectedTurns==6 && stats.contentions==7);
    rig.work();
}

/* What the desktop waits for stays where it can be interrupted, and has the GPU before work that has had more of it. */
static void awaited()
{
    Rig rig;
    Client heavy(rig,"heavy"),app(rig,"app"),server(rig,"server",true);
    Rig::surface(1,Page,{&app.task,&server.task});
    const auto written=app.import(1),read=server.import(1);
    const auto hq=heavy.queue(),q=app.queue(),other=app.queue(),sq=server.queue(),sq2=server.queue();
    const auto e=app.event();
    rig.settle();
    rig.lasts[100]=40000000;
    heavy.submit(hq.handle,{{heavy.ib(100)}});
    CHECK(!rig.step());
    app.submit(other.handle,{{app.ib(10)}});
    app.submit(other.handle,{{app.ib(11)},{},{},{{e.handle,1}}});
    app.submit(q.handle,{{app.ib(12)},{},{{e.handle,1}}});
    app.submit(q.handle,{{app.ib(13)},{{written.handle,GpuSurfaceWrite,0}}});
    server.submit(sq.handle,{{server.ib(2)},{{read.handle,GpuSurfaceRead,0}}});
    CHECK(!rig.onRing(A830Rings::Desktop));
    server.submit(sq2.handle,{{server.ib(3)}});
    rig.work();
    CHECK((rig.ran==Tags{3,10,11,12,13,2,100}));
}

/* The desktop's job goes in the middle of another's, unless it needs what that one makes. */
static void across()
{
    Rig rig;
    Client app(rig,"app"),server(rig,"server",true);
    Rig::surface(1,Page,{&app.task,&server.task});
    const auto written=app.import(1),read=server.import(1);
    const auto q=app.queue(),sq=server.queue(),other=server.queue();
    rig.settle();
    rig.pause_at=10;
    app.submit(q.handle,{{app.ib(10)},{{written.handle,GpuSurfaceWrite,0}}});
    rig.run();
    server.submit(sq.handle,{{server.ib(1)},{{read.handle,GpuSurfaceRead,0}}});
    app.submit(q.handle,{{app.ib(11)},{{written.handle,GpuSurfaceWrite,0}}});
    server.submit(sq.handle,{{server.ib(2)},{{read.handle,GpuSurfaceRead,0}}});
    CHECK(!rig.onRing(A830Rings::Desktop));
    server.submit(other.handle,{{server.ib(3)}});
    CHECK(rig.onRing(A830Rings::Desktop)==1 && rig.step());
    CHECK(rig.ran==Tags{3});
    rig.interrupt();
    CHECK(rig.step() && !rig.onRing(A830Rings::Desktop));
    rig.interrupt();
    CHECK(rig.onRing(A830Rings::Desktop)==1 && rig.onRing()==2);
    rig.run();
    CHECK((rig.ran==Tags{3,10,1,11,2}));

    /* A job of several command buffers can be left in each of them. */
    enum : uint32_t {More=Rig::Continued|20};
    rig.ran.clear();
    rig.pause_at=20;
    app.submit(q.handle,{{app.ib(20),app.ib(More),app.ib(21),app.ib(22)}});
    rig.run();
    server.submit(other.handle,{{server.ib(4)}});
    rig.pause_at=21;
    while(rig.step())rig.interrupt();
    server.submit(other.handle,{{server.ib(5)}});
    rig.run();
    CHECK((rig.ran==Tags{4,20,More,5,21,22}));
}

/* The governor hears of a job when the GPU gets it, whoever let it go. */
static void governor()
{
    Rig rig;
    Client a(rig);
    const auto q=a.queue();
    const auto e=a.event();
    a.submit(q.handle,{{a.ib(1)},{},{{e.handle,1}}});
    CHECK(!rig.placed);
    CHECK(!rig.device.signal(a.c,{e.handle,1}));
    CHECK(rig.placed==1);
    rig.run();
    CHECK(rig.placed==1);
}

static void limits()
{
    Rig rig(UINT64_C(4)<<20,UINT64_C(1)<<20);
    Client app(rig,"app"),server(rig,"server",true);
    /* Addresses run short: the render server still gets some. */
    std::vector<GpuRange> taken(113);
    for(GpuRange &range:taken)CHECK(!rig.space.reserve(&range,GpuMemoryMaxBytes));
    Rig::surface(9,Page,{&app.task,&server.task});
    GpuBoCreated b{};
    CHECK(app.create(&b,{0,Page,GpuBoNew,GpuBoUnbacked})==kIOReturnNoResources);
    CHECK(app.create(&b,{9,0,GpuBoSurface,0})==kIOReturnNoResources);
    CHECK(!server.create(&b,{0,Page,GpuBoNew,GpuBoUnbacked}) && !server.create(&b,{9,0,GpuBoSurface,0}));
    for(GpuRange &range:taken)rig.space.release(&range);
    CHECK(!app.create(&b,{0,Page,GpuBoNew,GpuBoUnbacked}));
    rig.settle();
    for(int i=0;i<4;++i) {rig.device.tick();rig.settle();}
    CHECK(!rig.device.wiredBytes());
    /* Surfaces count like buffers: what goes over the app's part fails its job, and the server's part stays the server's. */
    Client wide(rig,"wide");
    const uint64_t large=UINT64_C(2)<<20;
    const Pages &first=*Rig::surface(1,large,{&wide.task})->memory->pages,&second=*Rig::surface(2,large,{&wide.task})->memory->pages;
    const Pages &shown=*Rig::surface(3,UINT64_C(1)<<20,{&server.task})->memory->pages;
    const auto one=wide.import(1),two=wide.import(2);
    const auto q=wide.queue();
    rig.settle();
    CHECK(first.wired==1 && !second.wired);
    wide.submit(q.handle,{{wide.ib(1)},{{one.handle,GpuSurfaceRead,0}}});
    wide.submit(q.handle,{{wide.ib(2)},{{one.handle,GpuSurfaceRead,0},{two.handle,GpuSurfaceRead,0}}});
    rig.run();
    CHECK(rig.ran==Tags{1} && wide.slot(q.fault_slot)==2 && wide.slot(q.value_slot)==2);
    const auto mine=server.import(3);
    const auto sq=server.queue();
    server.submit(sq.handle,{{server.ib(3)},{{mine.handle,GpuSurfaceRead,0}}});
    rig.run();
    CHECK((rig.ran==Tags{1,3}) && shown.wired==1);
    for(int i=0;i<4;++i) {rig.device.tick();rig.settle();}
    CHECK(rig.device.wiredBytes()==3*Page);
    /* Jobs that wait for ever: a program gets no more than so many. */
    const auto never=wide.event();
    uint64_t value;
    size_t jobs=0;
    while(jobs<100000 && !wide.submit(q.handle,{{},{},{{never.handle,1}}},&value))++jobs;
    CHECK(jobs>=1024 && jobs<100000);
    CHECK(server.submit(sq.handle,{{server.ib(4)}}));
    rig.run();
    CHECK(rig.ran.back()==4);
}

static void waiting()
{
    Rig rig;
    Client a(rig);
    const auto q=a.queue();
    const auto e=a.event(1);
    a.submit(q.handle,{{a.ib(1)}});
    CHECK(a.wait({{q.handle,1}},now())==kIOReturnTimeout);
    CHECK(!a.wait({{q.handle,1},{e.handle,1}},now(),GpuWaitAny));
    std::vector<GpuPoint> many(9,{e.handle,1});
    CHECK(!a.wait(many,UINT64_MAX));
    many.back().handle=0;
    CHECK(a.wait(many,UINT64_MAX)==kIOReturnBadArgument);
    CHECK(a.wait({{q.handle,1},{e.handle,1}},now()+2000000)==kIOReturnTimeout);
    CHECK(!HostLastExact());
    IOReturn status=kIOReturnBusy;
    std::thread waiter([&] {status=a.wait({{q.handle,1},{e.handle,2}},UINT64_MAX);});
    while(!rig.device.lost() && !a.c->slots.waiting)std::this_thread::yield();
    rig.run();
    CHECK(!rig.device.signal(a.c,{e.handle,2}));
    waiter.join();
    CHECK(!status);
    /* An interrupt that got lost costs a second at most, whoever waits. */
    a.submit(q.handle,{{a.ib(9)}});
    CHECK(rig.step() && a.slot(q.value_slot)==1);
    rig.device.tick();
    rig.settle();
    CHECK(a.slot(q.value_slot)==2);
    /* Without the interrupt a wait looks for itself. */
    rig.polled=true;
    a.submit(q.handle,{{a.ib(2)}});
    CHECK(rig.step() && !a.wait({{q.handle,3}},now()+UINT64_C(5000000000)));
    /* The connection closes under a wait. */
    std::thread stuck([&] {status=a.wait({{e.handle,100}},UINT64_MAX);});
    while(!a.c->slots.waiting)std::this_thread::yield();
    rig.device.close(a.c);
    stuck.join();
    CHECK(status==kIOReturnAborted);
}

static void sharedEvents()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b");
    const auto mine=a.event(4);
    GpuTimeline *port=rig.device.copyEvent(a.c,mine.handle);
    CHECK(port && !rig.device.copyEvent(b.c,mine.handle+(UINT64_C(1)<<32)) && !rig.device.copyEvent(a.c,a.queue().handle));
    const auto theirs=b.event(0,port);
    port->release();
    CHECK(b.slot(theirs.value_slot)==4);
    const auto q=b.queue();
    b.submit(q.handle,{{b.ib(1)},{},{{theirs.handle,5}}});
    CHECK(!rig.step());
    CHECK(!rig.device.signal(a.c,{mine.handle,5}));
    rig.run();
    CHECK(rig.ran==Tags{1} && b.slot(theirs.value_slot)==5);
    /* A program may open it as often as it likes; each handle ends for itself. */
    std::vector<GpuEventCreated> many;
    port=rig.device.copyEvent(a.c,mine.handle);
    for(int i=0;i<5000;++i)many.push_back(b.event(0,port));
    port->release();
    for(const auto &e:many) {CHECK(b.slot(e.value_slot)==5);CHECK(!rig.device.closeHandle(b.c,e.handle));}
    CHECK(b.slot(theirs.value_slot)==5 && b.wait({{theirs.handle,6}},now())==kIOReturnTimeout);
    a.quit();                                          /* the event lives on in b */
    b.submit(q.handle,{{b.ib(2)},{},{},{{theirs.handle,6}}});
    rig.run();
    CHECK(b.slot(theirs.value_slot)==6);
}

static void dying()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b");
    Rig::surface(1,Page,{&a.task,&b.task});
    const auto in_a=a.import(1),in_b=b.import(1);
    const auto never=a.event(),shared=a.event();
    GpuTimeline *port=rig.device.copyEvent(a.c,shared.handle);
    const auto theirs=b.event(0,port);
    port->release();
    const auto q=a.queue();
    a.submit(q.handle,{{a.ib(1)}});
    a.submit(q.handle,{{a.ib(2)},{{in_a.handle,GpuSurfaceWrite,0}},{{never.handle,1}},{{shared.handle,8}}});
    b.submit(b.queue().handle,{{b.ib(3)},{{in_b.handle,GpuSurfaceRead,0}}});
    /* a goes, and with it whoever would have signalled: nobody is left waiting for it. */
    a.quit();
    rig.run();
    CHECK((rig.ran==Tags{1,3}) && b.slot(theirs.value_slot)==8 && rig.faults.empty());
}

/* A writer hangs. Its reader is on the same connection, but in a different queue. */
static void recoveryOfQueues()
{
    Rig rig;
    Client a(rig);
    Rig::surface(1,Page,{&a.task});
    const auto image=a.import(1);
    const auto writer=a.queue(),reader=a.queue();
    const auto gate=a.event(),done=a.event();
    a.submit(writer.handle,{{a.ib(1)},{{image.handle,GpuSurfaceWrite,0}}});
    a.submit(reader.handle,{{a.ib(2)},{{image.handle,GpuSurfaceRead,0}}});
    a.submit(reader.handle,{{a.ib(3)}});
    a.submit(reader.handle,{{a.ib(4)}});
    /* Both queues wait on the same gate. Only the writer's tail should skip the wait and signal. */
    a.submit(writer.handle,{{a.ib(5)},{},{{gate.handle,1}},{{done.handle,1}}});
    a.submit(reader.handle,{{a.ib(6)},{},{{gate.handle,1}}});
    rig.hang_at=1;
    rig.run();
    CHECK(rig.ran.empty() && rig.onRing()==2);
    CHECK(rig.recover(true)==1);
    rig.run();
    CHECK((rig.ran==Tags{2,3,4}));
    CHECK(a.slot(writer.fault_slot)==2 && a.slot(writer.value_slot)==2 && a.slot(done.value_slot)==1);
    CHECK(!a.slot(reader.fault_slot) && a.slot(reader.value_slot)==3);
    CHECK(!rig.device.signal(a.c,{gate.handle,1}));
    rig.run();
    CHECK((rig.ran==Tags{2,3,4,6}) && a.slot(reader.value_slot)==4 && !a.slot(reader.fault_slot));
}

/* The reader sees only the skipped writer. The earlier write must still precede the read. */
static void skippedWriter()
{
    Rig rig;
    Client a(rig);
    Rig::surface(1,Page,{&a.task});
    const auto s=a.import(1);
    const auto bad=a.queue(),writer=a.queue(),reader=a.queue();
    a.submit(bad.handle,{{a.ib(1)}});
    a.submit(writer.handle,{{a.ib(2)}});
    a.submit(writer.handle,{{a.ib(3)}});
    a.submit(writer.handle,{{a.ib(4)},{{s.handle,GpuSurfaceWrite,0}}});
    a.submit(bad.handle,{{a.ib(5)},{{s.handle,GpuSurfaceWrite,0}}});
    a.submit(reader.handle,{{a.ib(6)},{{s.handle,GpuSurfaceRead,0}}});
    rig.hang_at=1;
    rig.run();
    CHECK(rig.onRing()==2);
    CHECK(rig.recover(true)==1);
    rig.run();
    CHECK((rig.ran==Tags{2,3,4,6}));
    CHECK(a.slot(bad.fault_slot)==2 && !a.slot(writer.fault_slot) && !a.slot(reader.fault_slot));
}

static void recoveryLimits()
{
    /* Changing queues cannot dodge the connection's limit. The render server remains exempt. */
    for(bool server:{false,true}) {
        Rig rig;
        Client a(rig,"client",server);
        rig.hang_at=1;
        const auto other=a.queue();
        for(unsigned i=0;i<GpuConnection::MaxHangs;++i) {
            a.submit(a.queue().handle,{{a.ib(1)}});
            a.submit(other.handle,{{a.ib(2)}});
            rig.run();
            CHECK(rig.onRing()==2);
            const bool revoked=!server && i+1==GpuConnection::MaxHangs;
            CHECK(rig.recover(true)==(revoked?0u:1u));
            rig.run();
            CHECK(a.slot(other.value_slot)==i+1 && a.slot(other.fault_slot)==(revoked?i+1:0));
            CHECK(rig.ran.size()==(revoked?i:i+1));
        }
        uint64_t value=0;
        CHECK(a.submit(other.handle,{{a.ib(3)}},&value)==(server?kIOReturnSuccess:kIOReturnNotPermitted));
        rig.run();
    }

    /* A close cannot reach the jobs still on the ring. A rewind brings them back after the close. */
    Rig rig;
    Client a(rig);
    a.submit(a.queue().handle,{{a.ib(1)}});
    a.submit(a.queue().handle,{{a.ib(2)}});
    rig.hang_at=1;
    rig.run();
    CHECK(rig.onRing()==2);
    a.quit();
    CHECK(!rig.recover(true));
    rig.run();
    CHECK(rig.ran.empty() && rig.pages_done==1);
}

static void recovery()
{
    Rig rig;
    Client bad(rig,"bad"),good(rig,"good");
    Rig::surface(1,Page,{&bad.task,&good.task});
    const auto in_bad=bad.import(1),in_good=good.import(1);
    const auto bq=bad.queue(),gq=good.queue();
    const auto flag=bad.event();
    good.submit(gq.handle,{{good.ib(1)}});
    bad.submit(bq.handle,{{bad.ib(2)},{{in_bad.handle,GpuSurfaceWrite,0}},{},{{flag.handle,1}}});
    good.submit(gq.handle,{{good.ib(3)},{{in_good.handle,GpuSurfaceRead,0}}});
    bad.submit(bq.handle,{{bad.ib(4)}});
    const auto bad_other=bad.queue();
    bad.submit(bad_other.handle,{{bad.ib(4)},{},{{bad.event().handle,1}},{{flag.handle,2}}});
    good.submit(gq.handle,{{good.ib(5)}});
    rig.hang_at=2;
    rig.run();
    CHECK(rig.ran==Tags{1} && rig.onRing()>1);
    rig.recover(true);
    /* The guilty job says so before it counts as done, and signals. */
    CHECK(bad.slot(bq.fault_slot)==1 && bad.slot(bq.value_slot)==1 && bad.slot(flag.value_slot)==1);
    rig.run();
    /* The rest of its queue goes the same way. The other queue still waits. */
    CHECK((rig.ran==Tags{1,3,5}));
    CHECK(good.slot(gq.value_slot)==3 && !good.slot(gq.fault_slot) && bad.slot(bq.value_slot)==2 && bad.slot(bq.fault_slot)==2);
    CHECK(!bad.slot(bad_other.value_slot) && !bad.slot(bad_other.fault_slot) && bad.slot(flag.value_slot)==1);
    CHECK(rig.lines.size()==1 && rig.lines[0].find("bad[100]")!=std::string::npos);
    /* It may go on, unless it does it again and again. */
    bad.submit(bq.handle,{{bad.ib(6)}});
    rig.run();
    CHECK(rig.ran.back()==6);
    uint64_t refused=0;
    for(int i=0;i<2;++i) {
        bad.submit(bq.handle,{{bad.ib(2)}});
        rig.run();
        rig.recover(true);
        rig.run();
    }
    /* Revocation releases even the other queue's held job, and bars every queue. */
    CHECK(bad.slot(bad_other.value_slot)==1 && bad.slot(bad_other.fault_slot)==1 && bad.slot(flag.value_slot)==2);
    CHECK(bad.submit(bq.handle,{{bad.ib(7)}},&refused)==kIOReturnNotPermitted);
    CHECK(bad.submit(bad_other.handle,{{bad.ib(7)}},&refused)==kIOReturnNotPermitted);
    good.submit(gq.handle,{{}});
    rig.run();

    /* The driver's own failure costs nobody a job, unless the GPU stands in the same one again. */
    good.submit(gq.handle,{{good.ib(6)}});
    rig.hang_at=6;
    rig.run();
    rig.recover(false);
    CHECK(good.slot(gq.value_slot)==4);
    rig.run();
    rig.recover(false);
    CHECK(good.slot(gq.value_slot)==5 && good.slot(gq.fault_slot)==5);

    /* The GPU is gone: every wait ends, nothing is taken any more. */
    IOReturn status=kIOReturnBusy;
    const uint64_t last=good.submit(gq.handle,{{good.ib(7)}});
    std::thread waiter([&] {status=good.wait({{gq.handle,last}},UINT64_MAX);});
    while(!good.c->slots.waiting)std::this_thread::yield();
    rig.device.halt(true);
    rig.device.lose();
    waiter.join();
    uint64_t value;
    CHECK(status==kIOReturnAborted && good.page->lost && good.submit(gq.handle,{{}},&value)==kIOReturnNotResponding);
}

/* The GPU stops with work on both rings. The job it stood in pays for it, not the desktop's, which could not interrupt that. */
static void recoveryOfBoth()
{
    enum : unsigned {High=A830Rings::Desktop,Low=1};
    Rig rig;
    Client bad(rig,"bad"),good(rig,"good"),server(rig,"server",true);
    const auto bq=bad.queue(),gq=good.queue(),sq=server.queue();
    bad.submit(bq.handle,{{bad.ib(10)}});
    good.submit(gq.handle,{{good.ib(20)}});
    rig.hang_at=10;
    rig.run();
    server.submit(sq.handle,{{server.ib(1)}});
    CHECK(!rig.step() && rig.onRing(High)==1 && rig.rings.current()==Low && rig.rings.overdue(now()+A830Rings::SwitchNs));
    rig.recover(true);
    CHECK(rig.rings.current()==High && bad.slot(bq.fault_slot)==1);
    rig.run();
    CHECK((rig.ran==Tags{1,20}) && !server.slot(sq.fault_slot) && !good.slot(gq.fault_slot));

    /* No job stands on the ring that the CP does not get away from. */
    rig.slow_switch=true;
    server.submit(sq.handle,{{server.ib(2)}});
    CHECK(!rig.step() && !rig.onRing(Low) && rig.rings.current()==Low);
    rig.slow_switch=false;
    rig.recover(true);
    good.submit(gq.handle,{{good.ib(21)}});
    rig.run();
    CHECK((rig.ran==Tags{1,20,2,21}) && server.slot(sq.value_slot)==2 && !server.slot(sq.fault_slot) && !good.slot(gq.fault_slot));
}

/* A job may take as long as it likes, for it makes room when it is asked to. With nobody else at work a tick asks. */
static void endless()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b"),server(rig,"server",true);
    const auto aq=a.queue(),bq=b.queue(),sq=server.queue();
    const auto ticks=[&](unsigned n) {while(n--) {rig.device.tick();rig.settle();}};
    rig.lasts[1]=20000000;
    a.submit(aq.handle,{{a.ib(1)}});
    CHECK(!rig.step());
    ticks(1);
    CHECK(rig.onRing()==1);
    ticks(1);
    CHECK(rig.onRing(A830Rings::Desktop)==1 && rig.rings.overdue(now()+A830Rings::SwitchNs));
    rig.work();
    CHECK(rig.ran==Tags{1} && rig.changes==3 && !rig.rings.overdue(UINT64_MAX) && !rig.ring_failures);
    ticks(3);
    CHECK(!rig.onRing());

    rig.hang_at=2;
    a.submit(aq.handle,{{a.ib(2)}});
    rig.run();
    ticks(2);
    CHECK(!rig.step() && rig.rings.overdue(now()+A830Rings::SwitchNs));
    rig.recover(true);
    CHECK(a.slot(aq.fault_slot)==2 && !rig.onRing());

    /* The desktop's own is asked, too. */
    rig.hang_at=3;
    server.submit(sq.handle,{{server.ib(3)}});
    rig.run();
    ticks(2);
    for(const uint64_t end=now()+UINT64_C(5000000000);!rig.rings.overdue(now()+A830Rings::SwitchNs) && now()<end;)rig.settle();
    CHECK(!rig.step() && rig.rings.overdue(now()+A830Rings::SwitchNs));
    rig.recover(true);
    CHECK(server.slot(sq.fault_slot)==1);

    /* Nobody waits for the job of a program that is gone, and nothing but a recovery ends it. That comes when no other program's job is
     * half done, for it would run that again from its beginning. */
    rig.hang_at=0;
    rig.lasts[4]=UINT64_MAX;
    rig.lasts[5]=60000000;
    rig.ran.clear();
    b.submit(bq.handle,{{b.ib(4)}});
    a.submit(aq.handle,{{a.ib(5)}});
    rig.work(20000000);
    CHECK(rig.onRing()==2);
    b.quit();
    ticks(3);
    CHECK(!rig.ring_failures && rig.onRing()==2);
    rig.work(400000000);
    CHECK(rig.ran==Tags{5} && rig.onRing()==1);
    ticks(2);
    CHECK(rig.ring_failures==1);
    a.submit(aq.handle,{{a.ib(6)}});
    CHECK(rig.onRing()==1);
    rig.recover(false);
    rig.run();
    CHECK((rig.ran==Tags{5,6}) && a.slot(aq.fault_slot)==2 && !rig.onRing());
}

/* All application rings can switch, but none can finish. A fourth program needs one of them. */
static void abandonedRings()
{
    GpuTime clock;
    Rig rig;
    Client a(rig),b(rig),c(rig),live(rig);
    const auto q=live.queue();
    for(Client *client:{&a,&b,&c}) {
        const uint32_t tag=client->c->id;
        rig.lasts[tag]=UINT64_MAX;
        client->submit(client->queue().handle,{{client->ib(tag)}});
    }
    for(unsigned i=0;i<20 && rig.changes<3;++i)rig.work(10000000);
    CHECK(rig.onRing()==3 && rig.changes>=3);
    a.quit();b.quit();c.quit();
    live.submit(q.handle,{{live.ib(10)}});
    for(unsigned tick=0;tick<2 && !rig.ring_failures;++tick) {
        rig.work(20000000);
        rig.device.tick();
        rig.settle();
    }
    CHECK(rig.ring_failures==1 && !live.slot(q.value_slot));
    rig.recover(false);
    rig.run();
    CHECK(rig.ran==Tags{10} && live.slot(q.value_slot)==1 && !live.slot(q.fault_slot) && !rig.onRing());
}

/* The desktop keeps two jobs ready. A live program needs either a ring or a signal from an abandoned job. */
enum class BlockedBy {Rings,Event,Surface,QueuedEvent,QueuedSurface,ChainedWrite,SkippedBind,BindChain};
enum class Waiter {Gpu,Cpu,TimedOut,LastFrame,WaitAny,Cursor,Bind};
static void abandonedUnderDesktop(BlockedBy why,Waiter who=Waiter::Gpu)
{
    GpuTime clock;
    Rig rig;
    Client a(rig),b(rig),c(rig),live(rig),server(rig,"WindowServer",true);
    const auto q=live.queue(),sq=server.queue();
    const bool chain=why==BlockedBy::BindChain;
    const bool bind=chain || why==BlockedBy::SkippedBind;
    const bool queued=chain || why==BlockedBy::QueuedEvent || why==BlockedBy::QueuedSurface || why==BlockedBy::ChainedWrite;
    const bool fill=why==BlockedBy::Rings || why==BlockedBy::QueuedEvent || why==BlockedBy::QueuedSurface;
    Client::Job producer{{a.ib(1)}},consumer{{live.ib(10)}};
    const auto signalToConsumer=[&](Client &from,auto &job) {
        const auto event=from.event();
        GpuTimeline *port=rig.device.copyEvent(from.c,event.handle);
        const auto shared=live.event(0,port);
        port->release();
        job.signals={{event.handle,1}};
        consumer.waits={{shared.handle,1}};
    };
    if(why==BlockedBy::Event || why==BlockedBy::QueuedEvent)signalToConsumer(a,producer);
    else if(why!=BlockedBy::Rings && why!=BlockedBy::SkippedBind) {
        Rig::surface(1,Page,{&a.task,&b.task,&live.task});
        producer.surfaces={{a.import(1).handle,GpuSurfaceWrite,0}};
        if(!chain && why!=BlockedBy::ChainedWrite)consumer.surfaces={{live.import(1).handle,GpuSurfaceRead,0}};
    }
    const auto aq=a.queue();
    if(queued) {
        /* Fill the ring before the signal or write. Only the first job ever starts. */
        rig.lasts[4]=UINT64_MAX;
        for(unsigned i=0;i<GpuScheduler::RingDepth;++i)a.submit(aq.handle,{{a.ib(4+i)}});
    } else rig.lasts[1]=UINT64_MAX;
    CHECK(a.submit(aq.handle,producer)==(queued?GpuScheduler::RingDepth+1u:1u));
    if(bind) {
        /* The bind must retire after its queue predecessor even when both are skipped. For
         * the longer chain, b has no ring. Its writer follows a's queued write, then the bind
         * and another queued draw alternate between the two lists before the live consumer. */
        Client &from=chain?b:a;
        const auto queue=chain?b.queue():aq;
        if(chain)CHECK(b.submit(queue.handle,{{b.ib(6)},{{b.import(1).handle,GpuSurfaceWrite,0}}})==1);
        Client::Binding binding{from.bo(Page,GpuBoSparse).handle,0,{{0,0,1}}};
        if(!chain)signalToConsumer(from,binding);
        CHECK(from.bind(queue.handle,binding)==2);
        if(chain) {
            Client::Job last{{b.ib(7)}};
            signalToConsumer(b,last);
            CHECK(b.submit(queue.handle,last)==3);
        }
    }
    if(why==BlockedBy::ChainedWrite) {
        /* A second writer must still follow the first after both owners quit. Only it signals the event. */
        Client::Job relay{{b.ib(6)},{{b.import(1).handle,GpuSurfaceWrite,0}}};
        signalToConsumer(b,relay);
        b.submit(b.queue().handle,relay);
    }
    if(fill)for(Client *client:{&b,&c}) {
        const uint32_t tag=client->c->id;
        rig.lasts[tag]=UINT64_MAX;
        client->submit(client->queue().handle,{{client->ib(tag)}});
    }
    rig.settle();
    rig.work(30000000);
    CHECK(rig.onRing(1)==(queued?unsigned(GpuScheduler::RingDepth):1u));
    CHECK(rig.onRing()==rig.onRing(1)+(fill?2u:0u) && (!fill || rig.changes>1));
    const bool surface=why==BlockedBy::Surface || why==BlockedBy::QueuedSurface;
    uint32_t *waiting=surface?&a.c->first->queue->waiting:&live.c->slots.waiting;
    std::vector<GpuTimeline *> timelines;
    if(bind) {
        timelines.push_back(a.c->first->queue);
        if(chain)timelines.push_back(b.c->first->queue);
        for(auto *t:timelines)t->retain();
        timelines.push_back(rig.device.copyEvent(live.c,consumer.waits.front().handle));
    }
    a.quit();b.quit();c.quit();
    const GpuIb draw=server.ib(20);
    rig.lasts[20]=bind?1000000000/120:8000000;
    unsigned sent=0;
    const auto feed=[&] {
        while(sent<server.slot(sq.value_slot)+2) {
            server.submit(sq.handle,{{draw}});
            ++sent;
        }
    };
    feed();
    GpuRun run{};
    const auto alternate=who==Waiter::WaitAny?live.event():GpuEventCreated{};
    if(who==Waiter::WaitAny)consumer.waits.push_back({alternate.handle,1});
    const auto wait=[&](uint64_t deadline) {
        if(surface)return rig.device.waitSurface(Rig::surfaces()[1].get(),deadline,&run);
        return live.wait(consumer.waits,deadline,who==Waiter::WaitAny?unsigned(GpuWaitAny):0);
    };
    std::thread cpu;
    std::atomic<IOReturn> status=kIOReturnBusy;
    if(who==Waiter::Gpu)live.submit(q.handle,consumer);
    else if(who==Waiter::Bind) {
        const auto sparse=live.bo(Page,GpuBoSparse);
        CHECK(live.bind(q.handle,{sparse.handle,0,{{0,0,1}},consumer.waits})==1);
    }
    else if(who==Waiter::TimedOut)CHECK(wait(now())==kIOReturnTimeout);
    else if(who!=Waiter::Cursor) {
        cpu=std::thread([&,start=now()] {
            HostSetTime(start);
            status=wait(UINT64_MAX);
        });
        while(status==kIOReturnBusy && !HostWaiting(waiting,true))std::this_thread::yield();
        CHECK(status==kIOReturnBusy);
    }
    const uint64_t begin=now();
    uint64_t tick=begin+1000000000;
    if(who==Waiter::Cursor)tick+=7700000;  // the probe lands in the final millisecond of a 120 Hz frame
    const bool control=who==Waiter::TimedOut || who==Waiter::WaitAny;
    // Allow 300 desktop jobs of up to 8.4 ms plus a 2 ms application turn and CP steps per job.
    const uint64_t limit=control?3500000000ull:7000000000ull;
    const auto step=[&] {
        if(rig.step())rig.interrupt();else rig.settle();
        /* With no more submissions the last desktop interrupt alone must finish the drain. */
        if(who!=Waiter::LastFrame || tick<=begin+2000000000ull)feed();
        if(now()>=tick) {
            if(who!=Waiter::LastFrame || tick<=begin+2000000000ull)CHECK(rig.onRing(A830Rings::Desktop)==2);
            rig.device.tick();rig.settle();
            if(who==Waiter::WaitAny && tick==begin+2000000000ull) {
                /* Another point wins after the probe, before the last desktop fence. */
                CHECK(!rig.device.signal(live.c,{alternate.handle,1}));
                cpu.join();
                CHECK(status==kIOReturnSuccess);
            }
            tick+=1000000000;
        }
    };
    if(who==Waiter::Cursor) {
        // Drive the manual clock from wake to wake. Even a probe inside a flip must find the
        // abandoned writer, and the drain must survive subsequent flips until the last fence.
        constexpr uint64_t period=1000000000/120,flush=1000000;
        unsigned flips=0,probes=0;
        auto flip=[&](uint64_t at) -> uint64_t {
            ++flips;
            CHECK(now()>=at && now()<at+flush && *waiting==1);
            CHECK(wait(now())==kIOReturnTimeout);  // nested nonblocking surface poll
            if(tick>=at && tick<at+flush)++probes;
            while(!rig.ring_failures && now()<at+period)step();
            if(!rig.ring_failures && now()-begin<limit)return at+period;
            CHECK(rig.ring_failures==1 && now()-begin<2100000000ull && probes==2);
            std::printf("120 Hz cursor: %u flips, %u probes, recovery at %.1f ms\n",flips,probes,double(now()-begin)/1e6);
            CHECK(flips>=240 && !rig.onRing(A830Rings::Desktop) && server.slot(sq.value_slot)>100);
            if(!rig.ring_failures)return 0;
            rig.recover(false);
            rig.work();  // drive replay to completion before the manual clock stops
            return UINT64_MAX;
        };
        GpuFrameWake wake{begin+period-flush,&flip,[](void *context,uint64_t at,unsigned) {
            return (*static_cast<decltype(flip) *>(context))(at);
        }};
        while(now()<wake.next)step();
        CHECK(!rig.device.waitSurface(Rig::surfaces()[1].get(),UINT64_MAX,&run,&wake) && run.done);
        CHECK(server.slot(sq.value_slot)==sent && !server.slot(sq.fault_slot) && !rig.onRing());
        return;
    }
    while(!rig.ring_failures && now()-begin<limit)step();
    if(bind) {
        const char *target=control?"expired wait":who==Waiter::Cpu?"CPU":who==Waiter::Gpu?"GPU":"bind";
        std::printf("120 Hz skipped bind%s to %s: %u frames, recoveries=%d at %.1f ms\n",
                    chain?" chain":"",target,sent,rig.ring_failures,double(now()-begin)/1e6);
        for(auto *t:timelines) {
            CHECK(!t->blocked && !t->blocker);
            t->release();
        }
    }
    if(control) {
        if(bind)CHECK(!live.c->slots.waiting && !HostWaiting(waiting));
        CHECK(!rig.ring_failures && server.slot(sq.value_slot)>300 && !server.slot(sq.fault_slot));
        return;
    }
    CHECK(status==kIOReturnBusy);
    CHECK(!live.slot(q.value_slot) && std::count(rig.ran.begin(),rig.ran.end(),10u)==0);
    CHECK(rig.ring_failures==1 && now()-begin<2100000000ull);
    CHECK(!rig.onRing(A830Rings::Desktop) && server.slot(sq.value_slot)>100);
    if(!rig.ring_failures) {
        if(cpu.joinable()) {rig.device.lose();cpu.join();}
        return;
    }
    rig.recover(false);
    rig.work();
    if(cpu.joinable()) {
        cpu.join();
        CHECK(status==kIOReturnSuccess && (!surface || run.done));
    }
    if(bind)CHECK(!live.c->slots.waiting && !HostWaiting(waiting));
    const unsigned draws=who==Waiter::Gpu;
    CHECK(live.slot(q.value_slot)==draws+unsigned(who==Waiter::Bind) && !live.slot(q.fault_slot));
    CHECK(std::count(rig.ran.begin(),rig.ran.end(),10u)==draws);
    CHECK(server.slot(sq.value_slot)==sent && !server.slot(sq.fault_slot));
    CHECK(std::count(rig.ran.begin(),rig.ran.end(),20u)==sent && rig.ran.size()==sent+draws && !rig.onRing());
}

/* The worker takes the GPU after the reported job has finished. Its successor gets a clean replay. */
static void lateFence()
{
    GpuTime clock;
    Rig rig;
    Client server(rig,"WindowServer",true);
    const auto a=server.queue(),b=server.queue();
    server.submit(a.handle,{{server.ib(1)}});
    server.submit(b.handle,{{server.ib(2)}});
    rig.settle();
    CHECK(rig.onRing(A830Rings::Desktop)==2);
    rig.rings.noteFault();
    CHECK(rig.step() && rig.ran==Tags{1});
    rig.device.halt(true);
    rig.rings.wipe();
    uint32_t replayed=0;
    CHECK(!rig.device.rewind(true,&replayed) && replayed==1);
    CHECK(server.slot(a.value_slot)==1 && !server.slot(b.value_slot) && !server.slot(b.fault_slot));
    rig.restart();
    rig.device.halt(false);
    rig.interrupt();
    rig.work();
    CHECK((rig.ran==Tags{1,2}) && server.slot(b.value_slot)==1 && !server.slot(b.fault_slot));
}

/* Drive the service thread while suspend is waiting for the real rings to drain. */
struct SuspendWatchdog {
    A830PowerState power;
    A830Recovery recovery;
    std::function<void()> atSubmitted,atReport,duringDrain;

    void suspend()
    {
        resetAll();
        A830PowerOps ops=gPowerOps;
        ops.context=this;
        ops.lastSubmitted=[](void *context) {
            auto &s=*static_cast<SuspendWatchdog *>(context);
            if(s.atSubmitted)std::exchange(s.atSubmitted,nullptr)();
            return Rig::current()->rings.submitted();
        };
        ops.retired=[](void *) {return Rig::current()->rings.retired();};
        A830RecoveryOps rops=gRecoveryOps;
        rops.context=this;
        rops.sampleJob=[](void *,A830WatchdogSample *sample) {Rig::current()->rings.sampleJob(sample);};
        rops.noteFault=[](void *context,const A830WatchdogSample *sample) {
            auto &s=*static_cast<SuspendWatchdog *>(context);
            CHECK(sample && sample->retired==Rig::current()->rings.retired());
            if(s.atReport)std::exchange(s.atReport,nullptr)();
            Rig::current()->rings.noteFault(sample);
        };
        rops.gate=[](void *,uint8_t gate) {Rig::current()->device.halt(gate==A830GateRecovering);};
        rops.plan=[](void *,bool blame,uint32_t *replayed) {
            Rig &r=*Rig::current();
            r.rings.wipe();
            const uint32_t failed=r.device.rewind(blame,replayed);
            r.restart();
            return failed;
        };
        A830PowerEnv env=gPowerEnv;
        env.context=this;
        env.waitEvent=[](void *context,const void *,bool (*ready)(void *),void *arg,uint64_t deadline) {
            if(deadline) {gEnv.now=deadline;return;}
            gHw.at(A830PowerWinGpu,G(A8XX_RBBM_STATUS))=A8XX_RBBM_STATUS_GPU_BUSY_IGN_AHB_CP;
            static_cast<SuspendWatchdog *>(context)->duringDrain();
            gHw.at(A830PowerWinGpu,G(A8XX_RBBM_STATUS))=0;
            CHECK(ready(arg));
        };
        CHECK(!power.init(A830PowerConfig{},gIo,env,ops));
        CHECK(!recovery.init(A830RecoveryConfig{},gIo,env,ops,rops,&power));
        power.start(2,2);
        CHECK(!power.suspend(nullptr) && power.phase()==A830PowerSlumber);
        CHECK(!atSubmitted && !atReport);
    }
};

/* A retires as the desktop yields. B is next on the same ring but has never run. */
enum class Retirement {BeforeTick,BetweenSamples,AtReport};
static void suspendSwitch(Retirement when)
{
    GpuTime clock;
    Rig rig;
    Client server(rig,"WindowServer",true),app(rig);
    const auto a=server.queue(),b=server.queue(),q=app.queue();
    server.submit(a.handle,{{server.ib(1)}});
    server.submit(b.handle,{{server.ib(2)}});
    app.submit(q.handle,{{app.ib(3)}});
    SuspendWatchdog s;
    auto &watchdog=s.recovery;
    const auto retire=[&] {
        CHECK(rig.step() && rig.ran==Tags{1});
        HostAdvance(A830Rings::PatienceNs);
        rig.settle();
        CHECK(rig.rings.overdue(now()+A830Rings::SwitchNs));
    };
    s.duringDrain=[&] {
        const uint32_t before=rig.rings.retired();
        CHECK(!watchdog.watchdogTick(gEnv.now));
        gEnv.now+=A830Rings::SwitchNs;
        if(when==Retirement::BetweenSamples)s.atSubmitted=retire;
        else if(when==Retirement::AtReport)s.atReport=retire;
        else {
            HostAdvance(A830Rings::PatienceNs);
            rig.settle();
            CHECK(rig.step() && rig.ran==Tags{1} && rig.rings.overdue(now()+A830Rings::SwitchNs));
        }
        CHECK(watchdog.watchdogTick(gEnv.now)==(when==Retirement::AtReport));
        CHECK(rig.rings.retired()==before+1);
        if(when==Retirement::BetweenSamples && !watchdog.pending()) {
            rig.interrupt();
            rig.work();
        } else {
            /* Even if the switch never finishes, the reset must not fault B. */
            gEnv.now+=A830Rings::SwitchNs;
            if(!watchdog.pending())CHECK(watchdog.watchdogTick(gEnv.now));
            CHECK(watchdog.pending() && watchdog.runPending()==kIOReturnSuccess);
        }
    };
    s.suspend();
    const bool betweenSamples=when==Retirement::BetweenSamples;
    CHECK(watchdog.stats().recoveries==unsigned(!betweenSamples) && !watchdog.stats().jobsFailed);
    CHECK(server.slot(a.value_slot)==1 && server.slot(b.value_slot)==unsigned(betweenSamples) && !server.slot(b.fault_slot));
    CHECK(!s.power.resume(true,nullptr));
    rig.interrupt();
    rig.work();
    CHECK(rig.ran==(betweenSamples?Tags{1,3,2}:Tags{1,2,3}));
    CHECK(server.slot(b.value_slot)==1 && !server.slot(b.fault_slot) && app.slot(q.value_slot)==1 && !app.slot(q.fault_slot));
}

/* A switch completes without retiring either job. The arriving desktop did not cause the stall. */
enum class Handoff {BeforeTimeout,AtReport,AfterReport,Stuck,Overdue};
static void suspendHandoff(Handoff when)
{
    GpuTime clock;
    Rig rig;
    Client app(rig),server(rig,"WindowServer",true);
    const auto a=app.queue(),b=server.queue();
    app.submit(a.handle,{{app.ib(1)}});
    rig.pause_at=1;
    CHECK(!rig.step() && !rig.pause_at && rig.rings.current()==1);
    rig.slow_switch=true;
    server.submit(b.handle,{{server.ib(2)}});
    CHECK(!rig.step() && rig.rings.current()==1 && rig.rings.overdue(now()+A830Rings::SwitchNs));
    const uint32_t before=rig.rings.retired();
    const auto arrive=[&] {
        rig.slow_switch=false;
        rig.pause_at=2;
        CHECK(!rig.step() && !rig.pause_at && rig.rings.current()==A830Rings::Desktop);
        CHECK(rig.rings.retired()==before && rig.ran.empty());
    };
    SuspendWatchdog s;
    s.duringDrain=[&] {
        CHECK(!s.recovery.watchdogTick(gEnv.now));
        if(when==Handoff::BeforeTimeout)arrive();
        if(when==Handoff::AtReport)s.atReport=arrive;
        gEnv.now+=A830Rings::SwitchNs;
        if(when==Handoff::Overdue) {
            /* The switch deadline is also polled independently by DCVS. */
            A830WatchdogSample stalled;
            CHECK(rig.rings.overdue(now()+A830Rings::SwitchNs,&stalled));
            s.atReport=arrive;
            s.recovery.report(A830FaultWatchdog,stalled.job>>32,&stalled);
        } else CHECK(s.recovery.watchdogTick(gEnv.now));
        CHECK(s.recovery.pending());
        if(when==Handoff::AfterReport)arrive();
        CHECK(s.recovery.runPending()==kIOReturnSuccess);
    };
    s.suspend();
    const bool blame=when!=Handoff::BeforeTimeout;
    CHECK(s.recovery.stats().recoveries==1 && s.recovery.stats().jobsFailed==unsigned(blame));
    CHECK(!server.slot(b.fault_slot) && !server.slot(b.value_slot));
    CHECK(app.slot(a.fault_slot)==unsigned(blame));
    rig.slow_switch=false;
    CHECK(!s.power.resume(true,nullptr));
    rig.interrupt();
    rig.work();
    CHECK(rig.ran==(blame?Tags{2}:Tags{2,1}));
    CHECK(!server.slot(b.fault_slot) && server.slot(b.value_slot)==1 && !rig.onRing());
}

/* The GPU is lost while the kernel waits for a write that is no longer its surface's newest. */
static void lostWriters()
{
    Rig rig;
    Client a(rig,"a"),b(rig,"b");
    Rig::surface(1,Page,{&a.task,&b.task});
    const auto in_a=a.import(1),in_b=b.import(1);
    a.submit(a.queue().handle,{{a.ib(1)},{{in_a.handle,GpuSurfaceWrite,0}}});
    std::atomic<IOReturn> status=kIOReturnBusy;
    uint32_t &waiting=a.c->first->queue->waiting;
    std::thread cpu([&] {GpuRun run{};status=rig.device.waitSurface(Rig::surfaces()[1].get(),UINT64_MAX,&run);});
    while(!HostWaiting(&waiting))std::this_thread::yield();
    CHECK(!HostLastExact());
    b.submit(b.queue().handle,{{b.ib(2)},{{in_b.handle,GpuSurfaceWrite,0}}});
    uint32_t replayed=0;
    rig.device.halt(true);
    rig.device.rewind(false,&replayed);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   /* nothing runs: it no longer looks for itself */
    rig.device.lose();
    for(int i=0;i<100 && status==kIOReturnBusy;++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(status==kIOReturnAborted);
    GpuWakeup(&waiting);
    cpu.join();
}

/* What was unmapped while the GPU slept is not reached after it woke. */
static void asleep()
{
    Rig rig;
    Client a(rig);
    const auto q=a.queue();
    const GpuBoCreated b=a.bo();
    const uint64_t physical=rig.reach(b.iova);
    rig.asleep=true;
    CHECK(!rig.device.closeHandle(a.c,b.handle));
    rig.settle();
    a.submit(q.handle,{{a.ib(1)}});
    CHECK(rig.asleep && !rig.onRing());                /* the caller does not wait for the GPU to wake */
    rig.settle();
    CHECK(!rig.asleep && rig.reach(b.iova)!=physical && !rig.space.dead());
    rig.run();
    CHECK(rig.ran==Tags{1} && !rig.holders);
    /* While the GPU cannot be had, jobs wait for it. */
    rig.down=true;
    a.submit(q.handle,{{a.ib(2)}});
    CHECK(!rig.step());
    rig.down=false;
    rig.interrupt();
    rig.run();
    CHECK((rig.ran==Tags{1,2}));
    /* It left the rest's ring behind. Nobody touches either before it runs again, and then it begins with the desktop's. */
    CHECK(rig.rings.current()==1 && rig.rings.retired()==rig.rings.submitted());
    rig.asleep=true;
    rig.interrupt();
    CHECK(!rig.rings.failed());
    rig.asleep=false;
    rig.restart();
    a.submit(q.handle,{{a.ib(3)}});
    rig.run();
    CHECK((rig.ran==Tags{1,2,3}) && !rig.rings.failed());
}

/* A recovery begins while the job that hung still runs: what it reaches stays until the GPU stopped, and no longer. */
static void recovering()
{
    Rig rig;
    Client a(rig),b(rig,"b");
    const GpuBoCreated bo=a.bo();
    const uint64_t physical=rig.reach(bo.iova);
    bool stopped=false;
    rig.recovering=[&] {stopped=ram.at(physical) && rig.reach(bo.iova)==physical;};
    CHECK(!rig.device.closeHandle(a.c,bo.handle));
    rig.settle();
    CHECK(stopped && !ram.at(physical) && !rig.reach(bo.iova));
    b.submit(b.queue().handle,{{b.ib(1)}});
    CHECK(rig.reach(bo.iova)!=physical);
    rig.run();
    CHECK(rig.ran==Tags{1});
}

static void refusals()
{
    Rig rig;
    Client a(rig),b(rig);
    Rig::surface(1,Page,{&a.task});
    const auto q=a.queue();
    const auto e=a.event();
    const auto s=a.import(1);
    const GpuIb ib=a.ib(1),theirs=b.ib(2);
    const GpuBoCreated bo=a.bo(Page);
    uint64_t value=0;
    const auto refused=[&](uint64_t queue,const Client::Job &job) {return a.submit(queue,job,&value)==kIOReturnBadArgument;};
    CHECK(refused(e.handle,{{ib}}) && refused(q.handle+1,{{ib}}) && refused(0,{{ib}}));
    CHECK(refused(q.handle,{{{ib.iova,0,0}}}) && refused(q.handle,{{{ib.iova+2,1,0}}}) && refused(q.handle,{{{ib.iova,16,2}}}));
    CHECK(refused(q.handle,{{{ib.iova,Page/4+1,0}}}) && refused(q.handle,{{{ib.iova+(UINT64_C(1)<<33),1,0}}}));
    CHECK(refused(q.handle,{{theirs}}));               /* another program's commands */
    CHECK(refused(q.handle,{{},{{s.handle,0,0}}}) && refused(q.handle,{{},{{s.handle,4,0}}}) && refused(q.handle,{{},{{bo.handle,1,0}}}));
    CHECK(refused(q.handle,{{},{},{{bo.handle,1}}}) && refused(q.handle,{{},{},{},{{q.handle,1}}}));
    CHECK(rig.device.submit(a.c,"short",5,&value)==kIOReturnBadArgument);
    const GpuSubmit lies={q.handle,1,0,0,0};
    CHECK(rig.device.submit(a.c,&lies,sizeof lies,&value)==kIOReturnBadArgument);
    CHECK(a.submit(q.handle,{{ib}})==1);               /* none of them took a place in the queue */

    GpuBoCreated out{};
    const auto invalid=[&](GpuBoCreate request) {return a.create(&out,request)==kIOReturnBadArgument && !out.handle && !out.iova;};
    CHECK(invalid({0,0,GpuBoNew,0}) && invalid({1,Page,GpuBoNew,0}) && invalid({0,Page,GpuBoNew,32}) && invalid({0,Page,3,0}));
    CHECK(invalid({0,GpuMemoryMaxBytes+1,GpuBoNew,GpuBoUnbacked}) && invalid({1,Page,GpuBoSurface,0}) && invalid({1,0,GpuBoSurface,GpuBoGpuReadOnly}));
    CHECK(invalid({0x100001,Page,GpuBoPages,0}) && invalid({0x100000,100,GpuBoPages,0}) && invalid({0x100000,Page,GpuBoPages,GpuBoCached}));
    CHECK(a.create(&out,{0x900000,Page,GpuBoPages,0}) && !out.handle);
    uint32_t before;
    CHECK(rig.device.setBoState(a.c,{bo.handle,3,0},&before)==kIOReturnBadArgument);
    CHECK(rig.device.setBoState(a.c,{s.handle,GpuBoKeep,0},&before)==kIOReturnBadArgument);
    CHECK(rig.device.signal(a.c,{q.handle,5})==kIOReturnBadArgument && rig.device.signal(b.c,{e.handle+(UINT64_C(7)<<32),5})==kIOReturnBadArgument);
    CHECK(a.wait({},0)==kIOReturnBadArgument && a.wait({{bo.handle,1}},0)==kIOReturnBadArgument && a.wait({{e.handle,0}},0,2)==kIOReturnBadArgument);
    rig.run();
    CHECK(rig.ran==Tags{1} && rig.faults.empty() && rig.space.rangeCount()==2+2*GpuRings::Count+4);
}

static void clocks()
{
    Rig rig;
    rig.device.setClock(19200,5000000);                /* a millisecond of the counter */
    Client a(rig);
    CHECK(a.page->clock_zero==4000000);
    rig.device.setClock(38400,5000000);                /* the counter was seeded again */
    Client b(rig);
    CHECK(a.page->clock_zero==3000000 && b.page->clock_zero==3000000);

    /* What the CP writes, 10 s ahead of the CPU, against the moment it wrote it. */
    rig.cp_ahead=UINT64_C(192000000);
    const uint64_t iova=a.bo().iova;
    auto *slot=reinterpret_cast<volatile uint64_t *>(rig.cpu(iova,true));
    A830ClockPair pair{};
    unsigned looks=0;
    const uint64_t before=now();
    const auto look=[&] {
        if(++looks%3==0)rig.step();                    /* the CP answers a while after it was asked */
        return now();
    };
    CHECK(!a830PairClocks(rig.rings[A830Rings::Desktop],slot,iova,1000000000,look,&pair));
    CHECK(pair.cpu>=before && pair.cpu<=now());
    /* The two run at different rates: a job a minute later is as well placed as one right away. */
    rig.device.setClock(pair.gpu,pair.cpu);
    for(const uint64_t later:{UINT64_C(0),UINT64_C(60000000000)}) {
        const int64_t off=int64_t(a.page->clock_zero+GpuTicksToNs(rig.counter(pair.cpu+later))-pair.cpu-later);
        CHECK(off<1000000 && off>-1000000);
    }
    CHECK(a830PairClocks(rig.rings[A830Rings::Desktop],slot,iova,1000,now,&pair)==kIOReturnTimeout);   /* a CP that stands still */
}

/* The SMMU line is live before the ring. No diagnostic reader may see the initial zeroed page as an attached ring. */
static void ringPublication()
{
    NativeAdrenoRing ring;
    uint32_t words[2048],memptrs[16];
    NativeAdrenoRingIo io{};
    io.cookie=&ring;
    io.write32=[](void *,uint32_t,uint32_t) {return 0;};
    io.read32=[](void *,uint32_t,uint32_t *) {return 0;};
    io.more=[](void *)->IOReturn {return kIOReturnSuccess;};
    io.barrier=[](void *cookie) {CHECK(!static_cast<NativeAdrenoRing *>(cookie)->attached());return 1;};
    const auto attach=[&] {
        return ring.attach(&io,words,sizeof words,0x200000,memptrs,sizeof memptrs,0x310000,{0,0,0,false,7});
    };
    CHECK(attach()==kIOReturnIOError && !ring.attached());
    io.barrier=[](void *cookie) {CHECK(!static_cast<NativeAdrenoRing *>(cookie)->attached());return 0;};
    CHECK(!attach() && ring.attached() && ring.completed()==7 && ring.lastSubmitted()==7);
}

/* The CP between rings, without a scheduler: the machine checks who writes what and when. */
static void switching()
{
    GpuTime clock;
    enum : unsigned {High=A830Rings::Desktop,Low=1};
    Rig rig;
    Client a(rig);
    A830Rings &rings=rig.rings;
    std::map<uint32_t,GpuIb> ibs;
    const auto put=[&](unsigned ring,uint32_t tag) {
        const GpuIb ib=ibs.try_emplace(tag,ibs.count(tag)?ibs[tag]:a.ib(tag)).first->second;
        uint32_t words[4]={0,uint32_t(ib.iova),uint32_t(ib.iova>>32),ib.dwords},seq;
        CHECK(AdrenoPM4Type7(A8XX_PM4_CP_INDIRECT_BUFFER,3,words)==AdrenoPM4Success);
        return rings[ring].submitFramed(words,4,&seq,{1,0});
    };
    const auto done=[&](Tags tags) {
        const bool same=rig.ran==tags && !rig.onRing() && rings.retired()==rings.submitted();
        rig.ran.clear();
        return same;
    };
    CHECK(!put(High,1) && !put(Low,2) && rings.current()==High);
    rig.run();
    CHECK(done({1,2}) && rings.current()==Low && rig.changes==1);

    /* High's jobs go in the middle of Low's. What comes during the switch waits for its end, and the GPU counts as busy until then. */
    rig.pause_at=3;
    CHECK(!put(Low,3) && !put(Low,4));
    rig.run();
    rig.slow_switch=true;
    CHECK(!put(High,5) && !put(High,6) && !put(Low,7) && !rig.step());
    rings.look();
    CHECK(rig.ran.empty() && rings.current()==Low && rings.submitted()-rings.retired()==6);
    rig.slow_switch=false;
    rig.run();
    CHECK(done({5,6,3,4,7}) && rig.changes==3);

    /* A job ends while the CP is on its way out: nothing of it is lost. */
    CHECK(!put(Low,8) && rig.step() && !put(High,9));
    rig.run();
    CHECK(done({8,9}));

    /* High's jobs are never left in the middle, nor for Low before it has waited long enough. Its turn ends by itself, in the middle, too. */
    rig.lasts[10]=9000000; // A desktop job can outlast the wait.
    rig.pause_at=10;
    CHECK(!put(High,10));
    rig.run();
    CHECK(!put(Low,20) && !put(Low,21));
    const unsigned changes=rig.changes;
    const uint64_t began=now(),end=began+UINT64_C(10000000000);
    while(now()-began<8000000) {
        CHECK(!rig.step());
        rig.settle();
    }
    CHECK(rings.overdue(now()+A830Rings::SwitchNs) && rig.changes==changes && rig.ran.empty());
    while(rig.onRing(Low) && now()<end) {
        if(rig.onRing(High)<2)CHECK(!put(High,11));
        if(rig.changes<changes+2)rig.pause_at=20;     /* it takes longer than its turn */
        if(rig.step())rig.interrupt();else rig.settle();
    }
    const auto at20=std::find(rig.ran.begin(),rig.ran.end(),20u);
    CHECK(now()-began>=2*A830Rings::PatienceNs+A830Rings::TurnNs && rig.ran[0]==10 && at20[1]==21 && rig.changes>=changes+3);
    rig.run();
    CHECK(rings.current()==High && rig.ran.back()==11);
    rig.ran.clear();

    /* After Low finishes a turn early, an uncontested return to Low must not inherit the old TurnNs window. */
    CHECK(!put(Low,22) && !put(High,23));
    rig.run();
    CHECK(done({23,22}) && !rings.failed() && rig.faults.empty());

    /* The applications' rings take turns, however long their jobs are. */
    const unsigned alone=rig.changes;
    rig.lasts[24]=rig.lasts[25]=30000000;
    CHECK(!put(1,24) && !put(2,25));
    rig.work();
    CHECK(rig.changes-alone>=4 && rig.ran.size()==2);
    rig.ran.clear();

    /* Writes the GMU's fence dropped are given again. */
    CHECK(!put(Low,29));
    rig.run();
    CHECK(done({29}) && rings.current()==Low);
    rig.drops=3;
    CHECK(!put(High,30));
    rig.drops=3;
    rig.run();
    CHECK(done({30}) && !rings.failed());

    /* A switch that never ends, then a write that never arrives: only a recovery helps, and it starts with High. */
    rig.slow_switch=true;
    CHECK(!put(Low,40) && !rig.step() && !rings.overdue(now()) && rings.overdue(now()+A830Rings::SwitchNs) && !rings.failed());
    rig.slow_switch=false;
    rig.recover(false);
    CHECK(rings.current()==High && !rings.overdue(UINT64_MAX) && !put(High,41));
    rig.drops=~0u;
    CHECK(put(High,42) && rings.failed());
    rig.drops=0;
    rig.recover(false);
    rig.ran.clear();
    CHECK(!put(Low,43) && !put(High,44));
    rig.run();
    CHECK(done({44,43}) && !rings.failed() && rig.faults.empty());

    /* GX wakes between dwords. Retry only the lost half, including on a return to an address already in the registers. */
    const uint32_t smmu=A8XX_CP_CONTEXT_SWITCH_SMMU_INFO,restore=A8XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR;
    const Tags ordered={smmu,smmu+1,restore,restore+1,A8XX_CP_CONTEXT_SWITCH_CNTL};
    unsigned covered[GpuRings::Count][4]={};
    for(unsigned i=0;i<1024;++i) {
        const unsigned at=(i/GpuRings::Count)%4,to=(rings.current()+1)%GpuRings::Count;
        rig.writes.clear();
        rig.drop_reg=ordered[at];
        rig.drops=1;
        Tags expected=ordered;
        expected.insert(expected.begin()+at,ordered[at]);
        CHECK(!put(to,45) && rig.writes==expected && !rig.drops);
        rig.run();
        CHECK(done({45}) && rings.current()==to && !rings.failed());
        ++covered[to][at];
    }
    for(const auto &ring:covered)for(unsigned count:ring)CHECK(count==64);

    /* Neither a later dword nor the switch request may follow a timeout. Recovery must make a fresh switch possible. */
    for(unsigned at=0;at<4;++at) {
        const unsigned from=rings.current(),to=(from+1)%GpuRings::Count;
        rig.writes.clear();
        rig.drop_reg=ordered[at];
        rig.drops=NativeAdrenoRingWptrRetries;
        Tags expected(ordered.begin(),ordered.begin()+at);
        expected.insert(expected.end(),rig.drops,ordered[at]);
        CHECK(put(to,46)==kIOReturnTimeout && rings.failed() && rings[from].poisoned());
        CHECK(rig.writes==expected && !rig.drops && rig.ran.empty());
        rig.drop_reg=rig.drops=0;
        rig.recover(false);
        CHECK(!put(Low,47));
        rig.run();
        CHECK(done({47}) && !rings.failed());
    }
}

int main()
{
    std::setvbuf(stdout,nullptr,_IONBF,0);
    memory();closing();imports();budget();smallBudgets();purgeable();purgeRace();surfaces();arrivalPhases();surfacePages();
    order();surfaceOrder();promises();governor();limits();fairness();shares();desktop();desktopBacklog();awaited();across();zeros();cpuLocks();surfacePurge();waiting();sharedEvents();dying();
    recoveryOfQueues();skippedWriter();recoveryLimits();recovery();recoveryOfBoth();endless();lostWriters();asleep();recovering();refusals();clocks();ringPublication();switching();
    abandonedRings();lateFence();
    for(auto when:{Handoff::BeforeTimeout,Handoff::AtReport,Handoff::AfterReport,Handoff::Stuck,Handoff::Overdue})suspendHandoff(when);
    for(auto when:{Retirement::BeforeTick,Retirement::BetweenSamples,Retirement::AtReport})suspendSwitch(when);
    for(auto why:{BlockedBy::Rings,BlockedBy::Event,BlockedBy::Surface,BlockedBy::QueuedEvent,BlockedBy::QueuedSurface,
                  BlockedBy::ChainedWrite}) {
        abandonedUnderDesktop(why);
        if(why!=BlockedBy::Rings) {
            abandonedUnderDesktop(why,Waiter::Cpu);
            abandonedUnderDesktop(why,Waiter::TimedOut);
        }
    }
    abandonedUnderDesktop(BlockedBy::Surface,Waiter::Cursor);
    abandonedUnderDesktop(BlockedBy::QueuedEvent,Waiter::Bind);
    for(auto who:{Waiter::Cpu,Waiter::Gpu,Waiter::Bind,Waiter::TimedOut})abandonedUnderDesktop(BlockedBy::SkippedBind,who);
    abandonedUnderDesktop(BlockedBy::BindChain,Waiter::Bind);
    abandonedUnderDesktop(BlockedBy::Event,Waiter::LastFrame);
    abandonedUnderDesktop(BlockedBy::Event,Waiter::WaitAny);
    HostShutdown();
    if(!failures)std::puts("gpu device: ok");
    return failures!=0;
}
