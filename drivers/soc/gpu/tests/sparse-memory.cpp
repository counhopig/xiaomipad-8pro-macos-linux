/* SPDX-License-Identifier: MIT */
/* Addresses whose pages a program binds as it goes (GpuBoSparse, GpuMethodBind), against a modelled SMMU and CP. */
#include "GpuRig.h"
#include <random>

/* A program with a queue, a sparse buffer and memory to bind to it. */
struct Program : Client {
    GpuQueueCreated q=queue();
    GpuBoCreated sparse;
    explicit Program(Rig &r,uint64_t bytes=64*Page,const char *name="sparse"):Client(r,name),sparse(bo(bytes,GpuBoSparse)) {}
    uint64_t at(uint32_t page) const {return sparse.iova+page*uint64_t(Page);}
    uint64_t done() const {return slot(q.value_slot);}
    uint32_t *cpu(const GpuBoCreated &memory,uint32_t page) const {return reinterpret_cast<uint32_t *>(memory.cpu+page*uint64_t(Page));}
    void close(const GpuBoCreated &b) {CHECK(!rig.device.closeHandle(c,b.handle));rig.settle();}
};

static void nothing()
{
    for(const bool discards:{true,false}) {
        Rig rig;
        rig.discards=discards;
        Program a(rig);
        CHECK(!a.sparse.cpu && a.sparse.bytes==64*Page && a.sparse.iova%0x10000==0);
        for(uint32_t page=0;page<64;++page) {
            CHECK(!rig.load(a.at(page)));
            rig.store(a.at(page),page+1);
            CHECK(!rig.load(a.at(page)));
        }
        CHECK(rig.faults.size()==(discards?0:64));
        CHECK(!rig.cpu(a.at(64)));
        Program b(rig,Page);                           /* the page of zeros is asked for once */
        CHECK(!rig.load(b.at(0)));
        char text[4096];
        rig.device.describe(text,sizeof text);
        CHECK(std::strstr(text,discards?"unbound pages: lost":"unbound pages: a fault each"));
    }
}

static void binding()
{
    Rig rig;
    Program a(rig);
    const GpuBoCreated one=a.bo(8*Page),two=a.bo(8*Page,0);
    *a.cpu(one,5)=0x55;*a.cpu(one,6)=0x56;*a.cpu(two,1)=0x21;
    for(uint32_t page=0;page<64;++page)rig.load(a.at(page));   /* the TLB knows all of them */
    rig.flushed_mapped.clear();
    CHECK(a.bind(a.q.handle,{a.sparse.handle,one.handle,{{2,5,2}}})==1);
    CHECK(!a.done() && !rig.load(a.at(2)));
    rig.settle();
    CHECK(a.done()==1 && rig.load(a.at(2))==0x55 && rig.load(a.at(3))==0x56 && !rig.load(a.at(1)) && !rig.load(a.at(4)));
    rig.store(a.at(3)+4,7);
    CHECK(a.cpu(one,6)[1]==7);
    /* Other memory in the same place, one page of it twice, and more pieces in one call. */
    a.bind(a.q.handle,{a.sparse.handle,two.handle,{{3,1,1}}});
    rig.settle();
    CHECK(rig.load(a.at(3))==0x21 && rig.load(a.at(2))==0x55);
    a.bind(a.q.handle,{a.sparse.handle,two.handle,{{0,1,1},{9,1,1},{62,0,2}}});
    rig.settle();
    CHECK(rig.load(a.at(0))==0x21 && rig.load(a.at(9))==0x21 && rig.load(a.at(63))==0x21 && rig.load(a.at(3))==0x21 && !rig.load(a.at(10)));
    const auto cuts=rig.space.tlbStats().origins[unsigned(GpuCut::Rebind)];
    CHECK(cuts.removed==7 && cuts.gaps==60 && cuts.spans[0].cuts==2 && cuts.spans[1].cuts==1);
    CHECK(cuts.spans[1].transactions==1 && rig.space.tlbStats().writes==67);
    /* None again. */
    a.bind(a.q.handle,{a.sparse.handle,0,{{0,0,3},{63,0,1}}});
    rig.settle();
    for(uint32_t page:{0u,1u,2u,63u}) {
        CHECK(!rig.load(a.at(page)));
        rig.store(a.at(page),1);
    }
    CHECK(*a.cpu(two,1)==0x21 && *a.cpu(one,5)==0x55 && rig.load(a.at(9))==0x21 && rig.faults.empty());
    CHECK(a.done()==4 && !a.slot(a.q.fault_slot));

    /* No page leaves the TLB before it left the tables, for what is in one piece. */
    rig.flushed_mapped.clear();
    a.bind(a.q.handle,{a.sparse.handle,one.handle,{{0,0,8}}});
    rig.settle();
    CHECK(a.done()==5 && rig.flushed_mapped.empty() && rig.load(a.at(5))==0x55);
}

static void order()
{
    Rig rig;
    Program a(rig);
    const GpuBoCreated memory=a.bo(4*Page);
    *a.cpu(memory,0)=9;
    const GpuQueueCreated other=a.queue();
    const GpuEventCreated go=a.event(),done=a.event();
    /* After the job before it, before the one after it; the other queue does not wait. */
    a.submit(a.q.handle,{{a.ib(1)}});
    a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{0,0,1}}});
    a.submit(a.q.handle,{{a.ib(2)}});
    a.submit(other.handle,{{a.ib(3)}});
    rig.settle();
    CHECK(!rig.load(a.at(0)) && rig.onRing()==2);
    CHECK(rig.step());                                 /* one of the two queues */
    rig.interrupt();
    rig.run();
    CHECK(rig.load(a.at(0))==9 && a.done()==3 && rig.ran.size()==3);
    CHECK(std::find(rig.ran.begin(),rig.ran.end(),1u)<std::find(rig.ran.begin(),rig.ran.end(),2u));
    rig.ran.clear();
    /* It waits for an event, then for another queue's job that is on the ring but not done; its signal lets a job go. */
    a.bind(a.q.handle,{a.sparse.handle,0,{{0,0,1}},{{go.handle,1}},{{done.handle,4}}});
    a.submit(other.handle,{{a.ib(5)},{},{{done.handle,4}},{}});
    rig.run();
    CHECK(rig.load(a.at(0))==9 && rig.ran.empty());
    a.submit(a.queue().handle,{{a.ib(4)},{},{},{{go.handle,1}}});
    rig.settle();
    CHECK(rig.onRing()==1 && rig.load(a.at(0))==9);
    rig.run();
    CHECK(!rig.load(a.at(0)) && a.slot(done.value_slot)==4 && rig.ran==(std::vector<uint32_t>{4,5}));
    /* A thread that waits hears of it with nothing on the GPU. */
    a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{0,0,1}}});
    HostManualCalls(false);
    CHECK(!a.wait({{a.q.handle,5}},GpuNow()+UINT64_C(5000000000)));
    HostManualCalls(true);
    rig.settle();
    CHECK(HostCallsIdle(0));
    CHECK(rig.load(a.at(0))==9 && rig.faults.empty());
}

/* The GPU is busy, asleep, or in a recovery when pages change. */
static void meanwhile()
{
    Rig rig;
    Program a(rig,2048*Page);
    const GpuBoCreated memory=a.bo(1024*Page);
    const GpuQueueCreated other=a.queue();
    *a.cpu(memory,1)=1;*a.cpu(memory,700)=7;
    a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{1,1,1}}});
    rig.settle();
    a.submit(other.handle,{{a.ib(20)}});
    rig.settle();
    rig.pause_at=20;
    CHECK(!rig.step());                                /* a job of the other queue is in the middle */
    CHECK(rig.load(a.at(1))==1 && !rig.load(a.at(0)) && !rig.load(a.at(1500)));
    a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{0,700,1}}});
    a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{1000,200,700}}});   /* more than go page by page */
    rig.settle();
    CHECK(rig.load(a.at(1))==1 && rig.load(a.at(0))==7 && rig.load(a.at(1500))==7 && a.done()==3 && !a.slot(other.value_slot));
    rig.run();
    CHECK(a.slot(other.value_slot)==1);
    /* Asleep: nothing reaches the TLB, which forgets everything before the next job. */
    rig.asleep=true;
    a.bind(a.q.handle,{a.sparse.handle,0,{{1,0,1}}});
    rig.settle();
    a.submit(a.q.handle,{{a.ib(21)}});
    rig.run();
    CHECK(a.done()==5 && !rig.load(a.at(1)));
    /* In a recovery: the pages stay until the GPU cannot reach them. */
    bool recovered=false;
    rig.recovering=[&] {CHECK(rig.load(a.at(0))==7);rig.asleep=true;recovered=true;};
    a.bind(a.q.handle,{a.sparse.handle,0,{{0,0,1}}});
    rig.settle();
    CHECK(recovered && a.done()==6);
    a.submit(a.q.handle,{{a.ib(22)}});
    rig.run();
    CHECK(!rig.load(a.at(0)) && rig.load(a.at(1500))==7 && rig.faults.empty() && !rig.ring_failures);
}

static void lifetimes()
{
    Rig rig;
    const uint64_t wired=rig.device.wiredBytes();
    {
        Program a(rig);
        CHECK(rig.device.wiredBytes()==wired+Page);    /* its tables, and whose the pages are */
        GpuBoCreated memory=a.bo(4*Page),later=a.bo(Page);
        *a.cpu(memory,2)=3;
        const uint64_t physical=rig.reach(memory.iova+2*Page);
        a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{0,2,1},{7,2,1}}});
        a.close(memory);                               /* before the binding is done */
        CHECK(rig.load(a.at(0))==3 && rig.load(a.at(7))==3 && rig.reach(a.at(0))==physical);
        CHECK(rig.device.wiredBytes()==wired+6*Page);
        a.bind(a.q.handle,{a.sparse.handle,later.handle,{{0,0,1}}});
        rig.settle();
        CHECK(ram.at(physical) && rig.load(a.at(7))==3);
        a.bind(a.q.handle,{a.sparse.handle,0,{{7,0,1}}});
        rig.settle();
        rig.settle();
        CHECK(!ram.at(physical) && rig.device.wiredBytes()==wired+2*Page);
        /* The sparse one goes, while a job may use it, and what it was the last to keep goes with it. */
        a.close(later);
        a.submit(a.q.handle,{{a.ib(1)}});
        a.close(a.sparse);
        CHECK(rig.load(a.at(0))==0 && rig.reach(a.at(0)) && !rig.reach(later.iova+Page));
        rig.run();
        CHECK(!rig.reach(a.at(0)) && rig.device.wiredBytes()==wired+Page);   /* the IB */
    }
    CHECK(rig.device.wiredBytes()==wired && rig.faults.empty());
    /* A program that exits with everything bound, and with a binding that never got its turn. */
    const size_t resident=ram.resident();
    {
        Program dying(rig),same(rig,Page);
        const GpuBoCreated memory=dying.bo(16*Page);
        dying.bind(dying.q.handle,{dying.sparse.handle,memory.handle,{{0,0,16},{16,0,16},{40,8,8}}});
        rig.settle();
        dying.bind(dying.q.handle,{dying.sparse.handle,memory.handle,{{32,0,8}},{{dying.event().handle,1}},{}});
        rig.settle();
        CHECK(rig.pages_done==1);
        dying.quit();
        rig.settle();
        CHECK(rig.pages_done==2 && !rig.reach(memory.iova));
    }
    CHECK(rig.device.wiredBytes()==wired && ram.resident()<=resident+64);
}

static void refusals()
{
    Rig rig;
    Program a(rig);
    Client b(rig,"other");
    int client;
    Rig::surface(5,Page,{&a.task,&client});
    const GpuBoCreated memory=a.bo(4*Page),foreign=b.bo(4*Page),surface=a.import(5),empty=a.bo(4*Page,GpuBoUnbacked),second=a.bo(4*Page,GpuBoSparse);
    uint64_t value;
    const auto refused=[&](const Client::Binding &binding) {return a.bind(a.q.handle,binding,&value)==kIOReturnBadArgument;};
    CHECK(refused({memory.handle,memory.handle,{{0,0,1}}}) && refused({a.sparse.handle,second.handle,{{0,0,1}}}));
    CHECK(refused({a.sparse.handle,surface.handle,{{0,0,1}}}) && refused({a.sparse.handle,empty.handle,{{0,0,1}}}));
    CHECK(refused({a.sparse.handle,foreign.handle+(UINT64_C(77)<<32),{{0,0,1}}}) && refused({surface.handle,memory.handle,{{0,0,1}}}));
    CHECK(refused({a.sparse.handle,memory.handle,{}}) && refused({a.sparse.handle,memory.handle,{{0,0,0}}}));
    CHECK(refused({a.sparse.handle,memory.handle,{{64,0,1}}}) && refused({a.sparse.handle,memory.handle,{{0,1,4}}}));
    CHECK(refused({a.sparse.handle,memory.handle,{{UINT32_MAX,0,2}}}) && refused({a.sparse.handle,memory.handle,{{0,UINT32_MAX,2}}}));
    CHECK(refused({a.sparse.handle,memory.handle,{{2,0,2},{0,0,1}}}) && refused({a.sparse.handle,memory.handle,{{0,0,2},{1,0,1}}}));
    CHECK(refused({a.sparse.handle,0,{{0,1,1}}}) && refused({a.sparse.handle,memory.handle,{{0,0,1}},{{99,1}},{}}));
    GpuBoCreated out;
    CHECK(a.create(&out,{0,Page,GpuBoNew,GpuBoSparse|GpuBoCached})==kIOReturnBadArgument && a.create(&out,{0x1000,Page,GpuBoPages,GpuBoSparse})==kIOReturnBadArgument);
    /* What is bound stays backed, and what is sparse has no pages to give. */
    uint32_t before;
    CHECK(!a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{0,0,1}}},&value) && value==1);
    CHECK(rig.device.setBoState(a.c,{memory.handle,GpuBoVolatile,0},&before)==kIOReturnBusy);
    CHECK(!rig.device.setBoState(a.c,{memory.handle,GpuBoKeep,0},&before));
    CHECK(rig.device.setBoState(a.c,{a.sparse.handle,GpuBoVolatile,0},&before)==kIOReturnBadArgument);
    rig.settle();
    CHECK(a.done()==1);
}

/* The queue of a job that hung binds nothing more, and signals; the program's other one goes on. */
static void hung()
{
    Rig rig;
    Program a(rig);
    const GpuBoCreated memory=a.bo(Page);
    const GpuQueueCreated other=a.queue();
    const GpuEventCreated done=a.event();
    *a.cpu(memory,0)=5;
    rig.hang_at=66;
    a.submit(a.q.handle,{{a.ib(66)}});
    a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{0,0,1}},{},{{done.handle,1}}});
    rig.settle();
    CHECK(!rig.step());
    a.bind(other.handle,{a.sparse.handle,memory.handle,{{1,0,1}}});
    rig.settle();
    CHECK(rig.load(a.at(1))==5);
    rig.recover(true);
    rig.settle();
    CHECK(a.done()==2 && a.slot(a.q.fault_slot)==2 && a.slot(done.value_slot)==1);
    CHECK(!rig.load(a.at(0)) && rig.load(a.at(1))==5);
    a.bind(a.q.handle,{a.sparse.handle,memory.handle,{{0,0,1}}});
    rig.settle();
    CHECK(a.done()==3 && a.slot(a.q.fault_slot)==2 && rig.load(a.at(0))==5);
}

static void scarce()
{
    Rig rig(16*Page);
    Client a(rig);
    GpuBoCreated out;
    CHECK(a.create(&out,{0,UINT64_C(17)*256*Page,GpuBoNew,GpuBoSparse})==kIOReturnNoResources);
    const GpuBoCreated large=a.bo(UINT64_C(16)*256*Page,GpuBoSparse);
    CHECK(a.create(&out,{0,Page,GpuBoNew,GpuBoCached})==kIOReturnNoResources);
    CHECK(!rig.device.closeHandle(a.c,large.handle));
    CHECK(!a.create(&out,{0,Page,GpuBoNew,GpuBoCached}));
    /* Without a GPU to ask for its page there is no sparse memory, and nothing is left of the try. */
    const uint64_t wired=rig.device.wiredBytes();
    const size_t ranges=rig.space.rangeCount();
    rig.down=true;
    CHECK(a.create(&out,{0,Page,GpuBoNew,GpuBoSparse})==kIOReturnNotResponding);
    rig.settle();
    CHECK(rig.device.wiredBytes()==wired && rig.space.rangeCount()==ranges);
    rig.down=false;
}

/* Any bindings, by two queues in turn: what the GPU finds is what the model says. */
static void anything()
{
    enum : uint32_t {SparsePages=1200,MemoryPages=96};
    Rig rig;
    Program a(rig,SparsePages*uint64_t(Page));
    const GpuQueueCreated queues[]={a.q,a.queue()};
    const GpuEventCreated turn=a.event();
    std::mt19937 random(7);
    const auto below=[&](uint32_t n) {return uint32_t(random()%n);};
    std::vector<GpuBoCreated> memories;
    const auto fresh=[&](uint32_t tag) {
        const GpuBoCreated m=a.bo(MemoryPages*uint64_t(Page),below(2)?unsigned(GpuBoCached):0u);
        for(uint32_t page=0;page<MemoryPages;++page)*a.cpu(m,page)=tag<<8|page;
        return m;
    };
    for(uint32_t i=0;i<4;++i)memories.push_back(fresh(i+1));
    std::vector<uint32_t> model(SparsePages);
    uint32_t tags=4;
    for(uint32_t round=0;round<400;++round) {
        const uint32_t which=below(uint32_t(memories.size())+1);
        const GpuBoCreated *memory=which<memories.size()?&memories[which]:nullptr;
        std::vector<GpuBindRange> ranges;
        for(uint32_t page=below(200);page<SparsePages && ranges.size()<20;page+=1+below(150)) {
            const uint32_t pages=1+below(std::min(uint32_t(MemoryPages),SparsePages-page)),from=memory?below(MemoryPages-pages+1):0;
            ranges.push_back({page,from,pages});
            for(uint32_t i=0;i<pages;++i)model[page+i]=memory?*a.cpu(*memory,from+i):0;
            page+=pages;
        }
        if(ranges.empty())continue;
        a.bind(queues[round&1].handle,{a.sparse.handle,memory?memory->handle:0,ranges,{{turn.handle,round}},{{turn.handle,round+1}}});
        if(!below(8) && memory) {                      /* its pages stay as long as they are bound */
            a.close(*memory);
            memories[which]=fresh(++tags);
        }
        if(below(3))continue;
        rig.settle();
        CHECK(a.slot(turn.value_slot)==round+1);
        for(uint32_t i=0;i<200;++i) {
            const uint32_t page=below(SparsePages);
            if(!model[page])rig.store(a.at(page),1);
            CHECK(rig.load(a.at(page))==model[page]);
        }
    }
    rig.settle();
    for(uint32_t page=0;page<SparsePages;++page)CHECK(rig.load(a.at(page))==model[page]);
    a.bind(a.q.handle,{a.sparse.handle,0,{{0,0,SparsePages}}});
    rig.settle();
    rig.settle();
    CHECK(rig.device.wiredBytes()==memories.size()*MemoryPages*Page+GpuBuffer::sparseBytes(SparsePages*uint64_t(Page)) && rig.faults.empty());
}

int main()
{
    std::setvbuf(stdout,nullptr,_IONBF,0);
    nothing();binding();order();meanwhile();lifetimes();refusals();hung();scarce();anything();
    HostShutdown();
    if(!failures)std::puts("sparse memory: ok");
    return failures!=0;
}
