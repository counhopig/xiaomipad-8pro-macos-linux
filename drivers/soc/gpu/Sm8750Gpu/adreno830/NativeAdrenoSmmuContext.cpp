/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoSmmuContext.h"
#include <IOKit/IOLib.h>

static bool validProgrammer(const NativeAdrenoSmmuProgrammer *p)
{
    return p && p->io && p->claim && p->program && p->route && p->verify && p->fault && p->disable && p->discard;
}
IOReturn NativeAdrenoSmmuContext::prepare(uint64_t root,unsigned bank,unsigned asid,unsigned output_bits,unsigned input_bits)
{
    if(prepared_ || poisoned_)return kIOReturnBusy;
    /* ASID 0 is refused: ASID = bank + 1 keeps every bank's ASID unique while SCTLR.ASIDPNE does not stick (ARCHITECTURE 1.3 #3). */
    if(!root || (root&4095) || bank>63 || !asid || asid>0xffff || input_bits<32 || input_bits>48 || output_bits<32 || output_bits>48 ||
        root>=(UINT64_C(1)<<output_bits))return kIOReturnBadArgument;
    /* What the kit's encoder checks: the root is the whole pool, MAIR 0xff44 (NC, WB), the start level of input_bits. */
    tables_={input_bits,output_bits,root,1};
    root_={root,0xff44,1,0,4u-(input_bits-12u+8u)/9u,0};
    /* The adreno SMMU node is dma-coherent, so table walks are inner write-back (TCR IRGN/ORGN WBWA, SH IS). Terminate on a fault
     * (no stall) with HUPCF: a faulting transaction reads zeros or is dropped and the GPU does not hang (ARCHITECTURE 4.12.3). */
    config_=(ArmSmmu4KContextConfig){.lower=&tables_,.upper=nullptr,.lower_tables=&root_,.upper_tables=nullptr,.id0=0,.id2=0,
        .asid=asid,.coherent_walk=1,.stall_on_fault=0,.continue_after_fault=1};
    bank_=bank;prepared_=true;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSmmuContext::setUpperGuard(uint64_t physical)
{
    if(!prepared_ || programmed_ || poisoned_)return kIOReturnNotReady;
    if((physical&4095) || (physical && physical>=(UINT64_C(1)<<tables_.output_bits)))return kIOReturnBadArgument;
    upper_guard_=physical;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSmmuContext::program(const NativeAdrenoSmmuProgrammer *programmer,const ArmSmmu4KStream *streams,size_t count)
{
    if(!prepared_ || programmed_ || poisoned_ || !validProgrammer(programmer) || !streams || !count || count>MaxStreams)
        return kIOReturnBadArgument;
    for(size_t i=0;i<count;++i)
        for(size_t j=0;j<i;++j)
            if(streams[i].slot==streams[j].slot || streams[i].sid==streams[j].sid)return kIOReturnBadArgument;
    /* The kit encodes the image from the SMMU's actual IDs (S1TS, 4K granule, UBS/OAS); the programmer writes it. */
    ArmSmmu4KContextConfig actual=config_;
    actual.id0=programmer->id0;actual.id2=programmer->id2;
    ArmSmmu4KContextImage image;
    const ArmSmmu4KStatus encoded=ArmSmmu4KEncodeContext(&actual,&image);
    if(encoded!=ArmSmmu4KSuccess)return encoded==ArmSmmu4KUnsupported?kIOReturnUnsupported:kIOReturnBadArgument;
    programmer_=*programmer;config_.id0=programmer->id0;config_.id2=programmer->id2;
    for(size_t i=0;i<count;++i)streams_[i]=streams[i];
    stream_count_=count;
    report_={};
    /* From here a failure leaves every resource where it is: the board's release path faults what was claimed. */
    for(size_t i=0;i<count;++i) {
        const IOReturn claimed=programmer_.claim(programmer_.cookie,bank_,&streams_[i]);
        if(claimed!=kIOReturnSuccess) {poisoned_=true;return claimed;}
    }
    const uint64_t ttbr1=upper_guard_?(uint64_t(config_.asid)<<48|upper_guard_):0;
    const IOReturn status=programmer_.program(programmer_.cookie,bank_,&image,ttbr1,&report_);
    if(status!=kIOReturnSuccess) {poisoned_=true;return status;}
    if(!report_.context_offset) {poisoned_=true;return kIOReturnIOError;}
    programmed_=true;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSmmuContext::attach()
{
    if(!programmed_ || attached_ || poisoned_)return kIOReturnBadArgument;
    for(size_t i=routed_;i<stream_count_;++i) {
        const IOReturn status=programmer_.route(programmer_.cookie,bank_,&streams_[i]);
        if(status!=kIOReturnSuccess) {poisoned_=true;return status;}
        routed_=i+1;
    }
    attached_=true;
    return kIOReturnSuccess;
}
IOReturn NativeAdrenoSmmuContext::addStream(const ArmSmmu4KStream &stream)
{
    if(!attached_ || poisoned_)return kIOReturnBadArgument;
    if(stream_count_>=MaxStreams)return kIOReturnNoResources;
    for(size_t i=0;i<stream_count_;++i)
        if(streams_[i].slot==stream.slot || streams_[i].sid==stream.sid)return kIOReturnBadArgument;
    streams_[stream_count_++]=stream;
    IOReturn status=programmer_.claim(programmer_.cookie,bank_,&stream);
    if(status==kIOReturnSuccess)status=programmer_.route(programmer_.cookie,bank_,&stream);
    if(status!=kIOReturnSuccess) {poisoned_=true;return status;}
    routed_=stream_count_;
    return kIOReturnSuccess;
}
/* bytes 0: everything of the bank. */
IOReturn NativeAdrenoSmmuContext::flush(uint64_t iova,uint64_t bytes)
{
    enum : unsigned {Budget=262144};                   /* TLBSTATUS reads before the SMMU is given up */
    const uint64_t offset=report_.context_offset;
    /* Count only the kit's existing callbacks, including partial transactions. Its only 64-bit stores here are TLBIVAL,
     * its only reads TLBSTATUS. The first status read is not a retry. Keep the kit's validation of missing callbacks. */
    struct Transaction {
        const ArmSmmu4KIo *io;
        unsigned writes=0,reads=0;
        bool sync=false,asid=false;
    } tx{programmer_.io};
    ArmSmmu4KIo io{};
    io.cookie=&tx;io.register_bytes=tx.io->register_bytes;
    if(tx.io->barrier)io.barrier=[](void *p) {
        auto &t=*static_cast<Transaction *>(p);
        return t.io->barrier(t.io->cookie);
    };
    if(tx.io->write64)io.write64=[](void *p,size_t at,uint64_t value) {
        auto &t=*static_cast<Transaction *>(p);
        ++t.writes;
        return t.io->write64(t.io->cookie,at,value);
    };
    if(tx.io->write32)io.write32=[](void *p,size_t at,uint32_t value) {
        auto &t=*static_cast<Transaction *>(p);
        if(value==UINT32_MAX)t.sync=true;              /* TLBSYNC, unlike the 16-bit ASID */
        else t.asid=true;
        return t.io->write32(t.io->cookie,at,value);
    };
    if(tx.io->read32)io.read32=[](void *p,size_t at,uint32_t *value) {
        auto &t=*static_cast<Transaction *>(p);
        ++t.reads;
        return t.io->read32(t.io->cookie,at,value);
    };
    const uint64_t start=GpuNow();
    const auto status=bytes && bytes<=uint64_t(ArmSmmu4KTlbPageLimit)*4096?
        ArmSmmu4KSyncContextTlbPages(&io,offset,config_.asid,iova,bytes,Budget):
        ArmSmmu4KSyncContextTlb(&io,offset,config_.asid,Budget);
    maintenance_.ticks+=GpuNow()-start;
    maintenance_.ranges+=tx.writes!=0;
    maintenance_.asids+=tx.asid;
    maintenance_.writes+=tx.writes;
    maintenance_.syncs+=tx.sync;
    const unsigned retries=tx.reads?tx.reads-1:0;
    maintenance_.retries+=retries;
    if(retries>maintenance_.maxRetries)maintenance_.maxRetries=retries;
    return status?kIOReturnIOError:kIOReturnSuccess;
}
IOReturn NativeAdrenoSmmuContext::walk(GpuSpace &space)
{
    if(!attached_ || poisoned_)return kIOReturnBadArgument;
    const IOReturn status=programmer_.verify(programmer_.cookie,bank_,streams_,stream_count_);
    if(status)return status;
    return space.attach({this,tables_.table_physical,
        [](void *self,uint64_t iova,uint64_t bytes) {
            auto *const c=static_cast<NativeAdrenoSmmuContext *>(self);
            return c->awake([&] {return c->flush(iova,bytes);});
        },
        [](void *self) {
            auto *const c=static_cast<NativeAdrenoSmmuContext *>(self);
            return c->power_.still(c->power_.context);
        },
        [](void *self) {return static_cast<NativeAdrenoSmmuContext *>(self)->flush(0,0);},
        [](void *self) {
            auto *const c=static_cast<NativeAdrenoSmmuContext *>(self);
            c->programmer_.fault(c->programmer_.cookie,c->bank_,c->streams_,c->stream_count_);
        },
        [](void *self,uint64_t physical) {
            auto *const c=static_cast<NativeAdrenoSmmuContext *>(self);
            return c->awake([&] {return c->programmer_.discard(c->programmer_.cookie,c->bank_,physical);});
        }},&maintenance_);
}
