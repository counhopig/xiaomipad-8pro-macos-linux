/* SPDX-License-Identifier: MIT */
#include "GpuDevice.h"

static bool passed(uint32_t fence,uint32_t seq) {return int32_t(fence-seq)>=0;}
static uint64_t used(const GpuJob *job) {return __atomic_load_n(&job->owner->used,__ATOMIC_RELAXED);}

bool GpuScheduler::init(GpuRings *rings)
{
    rings_=rings;
    return completion_.init();
}

unsigned GpuScheduler::ringFor(GpuJob *job) const
{
    if(__atomic_load_n(&job->marking,__ATOMIC_ACQUIRE) || (job->cold && !job->skipped))return NotYet;
    unsigned ring=job->desktop?unsigned(GpuRings::Desktop):1;
    while(!job->desktop && ring<FreeRing && !(lanes_[ring].depth() && lanes_[ring].owner==job->owner))++ring;
    if(ring!=FreeRing && lanes_[ring].depth()>=RingDepth)return NotYet;
    /* A ring runs its jobs in order, so what waits for one may follow it there. The other rings' have to be done. */
    const auto met=[&](const GpuMoment &moment) {
        return !moment.timeline || moment.timeline->reached()>=moment.value ||
            (ring!=FreeRing && moment.timeline->promised[ring]>=moment.value);
    };
    bool all=met({job->queue,job->value-1});
    for(unsigned i=0;i<job->waitCount();++i)all&=met(job->wait()[i]);
    return all?ring:unsigned(NotYet);
}

/* The one the CP is on, if it can be: there is no switch to wait for. */
unsigned GpuScheduler::freeRing() const
{
    const unsigned current=rings_->current();
    if(current!=GpuRings::Desktop && !lanes_[current].depth())return current;
    for(unsigned ring=1;ring<GpuRings::Count;++ring)if(!lanes_[ring].depth())return ring;
    return NotYet;
}

IOReturn GpuScheduler::emit(GpuJob *job,unsigned on)
{
    const IOReturn status=rings_->submit(on,job->context,job->ib(),job->skipped?0:job->ibs,&job->seq);
    if(status)return status;
    job->queue->promised[on]=job->value;
    for(unsigned i=0;i<job->signals;++i) {
        const GpuMoment &moment=job->signal()[i];
        if(moment.value>moment.timeline->promised[on])moment.timeline->promised[on]=moment.value;
    }
    job->queue->served=++placed_;
    {
        GpuHeld held(completion_);
        Lane &lane=lanes_[on];
        lane.owner=job->owner;
        if(!lane.running.first)lane.busy_since=GpuNow();
        lane.running.add(job);
        __atomic_fetch_add(&lane.jobs,1,__ATOMIC_RELAXED);
    }
    return kIOReturnSuccess;
}

bool GpuCpuWait::reached(uint32_t i) const
{
    const Point &p=points[i];
    return (client?client->slots.load(p.slot):p.moment.timeline->reached())>=p.moment.value;
}

bool GpuCpuWait::ready() const
{
    uint32_t done=0;
    for(uint32_t i=0;i<count;++i)done+=reached(i);
    return any?done!=0:done==count;
}

bool GpuCpuWait::closed() const
{
    return client && __atomic_load_n(&client->closed,__ATOMIC_ACQUIRE);
}

void GpuScheduler::addWait(GpuCpuWait &wait)
{
    wait.at=&waiters_;wait.next=waiters_;
    if(wait.next)wait.next->at=&wait.next;
    waiters_=&wait;
}

void GpuScheduler::removeWait(GpuCpuWait &wait)
{
    *wait.at=wait.next;
    if(wait.next)wait.next->at=wait.at;
}

/* Under completion_: application rings still running the abandoned job seen at the last tick. */
unsigned GpuScheduler::stalledRings() const
{
    unsigned mask=0;
    for(unsigned ring=1;ring<GpuRings::Count;++ring) {
        const Lane &lane=lanes_[ring];
        const GpuJob *job=lane.running.first;
        if(job && job->skipped && job->seq==lane.ticked)mask|=1u<<ring;
    }
    return mask;
}

/* Under the device lock, outside the interrupt lock. Skipped jobs still advance their queue and
 * signals. The line is split between two lists, so a dependency can cross between them repeatedly.
 * Keep these temporary marks separate from the ring promises used by ringFor(). */
unsigned GpuScheduler::blockingRings(unsigned stalled) const
{
    constexpr unsigned apps=(1u<<GpuRings::Count)-2;
    const auto blocks=[&](const GpuMoment &wait) -> unsigned {
        const GpuTimeline *t=wait.timeline;
        if(!t || t->reached()>=wait.value)return 0;
        for(unsigned ring=1;ring<GpuRings::Count;++ring)
            if((stalled&(1u<<ring)) && t->promised[ring]>=wait.value)return 1u<<ring;
        return t->blocked>=wait.value?t->blocker:0;
    };
    const GpuJobList *const lists[]={&pending_,&binds_};
    const auto scan=[&](bool &changed) -> unsigned {
        for(const auto *list:lists)for(GpuJob *job=list->first;job;job=job->next) {
            unsigned mask=blocks({job->queue,job->value-1});
            for(unsigned i=0;!mask && i<job->waitCount();++i)mask=blocks(job->wait()[i]);
            /* A bind waits for real completions but does not need a ring of its own. */
            if(!mask && list==&pending_) {
                for(unsigned ring=1;!mask && ring<GpuRings::Count;++ring)
                    if((stalled&(1u<<ring)) && lanes_[ring].owner==job->owner)mask=1u<<ring;
                if(!mask && stalled==apps && ringFor(job)==FreeRing)mask=apps;
            }
            if(!mask)continue;
            if(!job->skipped)return mask;
            const auto mark=[&](GpuTimeline *t,uint64_t value) {
                if(value<=t->blocked)return;
                t->blocked=value;t->blocker=mask;
                changed=true;
            };
            mark(job->queue,job->value);
            for(unsigned i=0;i<job->signals;++i)mark(job->signal()[i].timeline,job->signal()[i].value);
        }
        /* A wait-any may already have succeeded while the thread is still waking up. */
        for(const GpuCpuWait *w=waiters_;w;w=w->next) {
            if(w->closed() || w->ready() || GpuNow()>=w->deadline)continue;
            for(uint32_t i=0;i<w->count;++i) {
                if(w->reached(i))continue;
                if(unsigned mask=blocks(w->points[i].moment))return mask;
            }
        }
        return 0;
    };
    /* Each retry raises at least one mark to a value from this finite set of jobs. */
    unsigned result;
    bool changed;
    do {
        changed=false;
        result=scan(changed);
    } while(!result && changed);
    const auto clear=[](GpuTimeline *t) {t->blocked=0;t->blocker=0;};
    for(const auto *list:lists)for(GpuJob *job=list->first;job;job=job->next)if(job->skipped) {
        clear(job->queue);
        for(unsigned i=0;i<job->signals;++i)clear(job->signal()[i].timeline);
    }
    return result;
}

IOReturn GpuScheduler::place(bool *placed)
{
    *placed=false;
    if(halted_)return kIOReturnSuccess;
    /* A timeout, cancellation or another signal can remove the last waiter during a drain. */
    if(draining_ && !blockingRings(draining_))drain(0);
    if(draining_) {
        GpuHeld held(completion_);
        if((stalledRings()&draining_)!=draining_)drain(0);   /* a blocking ring made progress */
        else {
            for(const Lane &lane:lanes_)
                if(lane.running.first && !lane.running.first->skipped)return kIOReturnSuccess;
            halted_=true;
            return kIOReturnIOError;
        }
    }
    IOReturn status=kIOReturnSuccess;
    for(;;) {                                          /* a job placed can be what an earlier one waits for */
        GpuJob **best=nullptr;
        unsigned on=NotYet;
        /* The desktop's, then what needs a ring, the program that has had the least first, and only then more for the rings that have
         * work, for one that always got more would never be free. A program's queues take turns. */
        const auto sooner=[&](const GpuJob *job,unsigned ring) {
            if(!best)return true;
            const GpuJob *const than=*best;
            const auto kind=[](unsigned to) {return to==FreeRing?1:to==GpuRings::Desktop?0:2;};
            if(kind(ring)!=kind(on))return kind(ring)<kind(on);
            if(ring==FreeRing && job->owner!=than->owner)return used(job)<used(than);
            return job->queue->served<than->queue->served;
        };
        for(GpuJob **at=&pending_.first;*at;at=&(*at)->next)
            if(const unsigned ring=ringFor(*at);ring!=NotYet && sooner(*at,ring)) {best=at;on=ring;}
        if(!best)break;
        GpuJob *const job=*best,*const next=job->next;
        if(on==FreeRing) {
            if((on=freeRing())==NotYet)break;
            rings_->enter(on,used(job));
        }
        if((status=emit(job,on)))break;
        *best=next;
        if(!next)pending_.last=best;
        *placed=true;
    }
    complete();                                        /* a short one may have passed before it was on the list */
    return status==kIOReturnBusy?kIOReturnSuccess:status;   /* a full ring: its next completion places more */
}

/* Under completion_, as end(). */
void GpuScheduler::finish(GpuJob *job,unsigned ring)
{
    if(rings_->used(ring)>used(job))__atomic_store_n(&job->owner->used,rings_->used(ring),__ATOMIC_RELAXED);
    job->queue->run={job->seq,lanes_[ring].busy_since,GpuNow()};
    __atomic_fetch_sub(&lanes_[ring].jobs,1,__ATOMIC_RELAXED);
    end(job);
}
void GpuScheduler::end(GpuJob *job)
{
    GpuTimeline &queue=*job->queue;
    if(job->skipped && queue.faults.slots)queue.faults.slots->store(queue.faults.slot,job->value);
    queue.advance(job->value);
    for(unsigned i=0;i<job->signals;++i)job->signal()[i].timeline->advance(job->signal()[i].value);
    done_.add(job);
}

/* What a job only promises to reach is not enough: the pages change now. */
GpuJob **GpuScheduler::nextBind()
{
    for(GpuJob **at=&binds_.first;*at;at=&(*at)->next) {
        GpuJob *const job=*at;
        bool all=job->queue->reached()>=job->value-1;
        for(unsigned i=0;i<job->waitCount();++i)all&=job->wait()[i].timeline->reached()>=job->wait()[i].value;
        if(all)return at;
    }
    return nullptr;
}
GpuJob *GpuScheduler::takeBind()
{
    GpuJob **const at=nextBind();
    if(!at)return nullptr;
    GpuJob *const job=*at;
    if(!(*at=job->next))binds_.last=at;
    return job;
}
void GpuScheduler::bound(GpuJob *job)
{
    GpuHeld held(completion_);
    end(job);
}

bool GpuScheduler::complete()
{
    rings_->look();
    GpuHeld held(completion_);
    bool any=false;
    for(unsigned ring=0;ring<GpuRings::Count;++ring) {
        Lane &lane=lanes_[ring];
        const uint32_t fence=rings_->completed(ring);
        for(;lane.running.first && passed(fence,lane.running.first->seq);any=true)finish(lane.running.pop(),ring);
    }
    return any;
}

bool GpuScheduler::ran(const GpuMoment &moment,GpuRun *run)
{
    GpuHeld held(completion_);
    if(moment.timeline->value!=moment.value)return false;
    *run=moment.timeline->run;
    return true;
}

GpuJob *GpuScheduler::takeDone()
{
    GpuHeld held(completion_);
    return done_.take();
}

bool GpuScheduler::tick()
{
    if(halted_)return true;
    const unsigned current=rings_->current();
    unsigned stalled;
    {
        GpuHeld held(completion_);
        stalled=stalledRings();
        unsigned occupied=0;
        bool abandoned=true,unchanged=true;
        for(unsigned ring=0;ring<GpuRings::Count;++ring) {
            Lane &lane=lanes_[ring];
            const GpuJob *const job=lane.running.first;
            if(job) {
                ++occupied;
                abandoned&=job->skipped;
                unchanged&=job->seq==lane.ticked;
            }
            lane.ticked=job?job->seq:0;
        }
        /* Switching between abandoned jobs can go on forever without freeing a ring. A reset would replay any live job. */
        if(occupied && unchanged && abandoned) {halted_=true;return false;}
        if(!stalled && (!unchanged || occupied!=1 || !lanes_[current].running.first))return true;
    }
    if(stalled) {
        /* Keep accepting work, but let live jobs finish before reclaiming an abandoned ring. */
        drain(blockingRings(stalled));
        return true;
    }
    uint32_t seq;
    return !rings_->submit(current==GpuRings::Desktop,0,nullptr,0,&seq);
}

GpuJob *GpuScheduler::rewind(bool blame,Replay &replay)
{
    complete();
    GpuJob *skipped=nullptr,*rest;
    {
        GpuHeld held(completion_);
        GpuJobList back;
        /* The CP has stopped. The stalled job can now be on a preempted ring, or already retired. */
        for(unsigned ring=0;ring<GpuRings::Count;++ring) {
            GpuJob *first=lanes_[ring].running.first;
            if(!first || !rings_->faultedJob(ring,first->seq))continue;
            if(blame || first->stood) {
                skipped=lanes_[ring].running.pop();
                skipped->skipped=true;
                finish(skipped,ring);
            } else first->stood=true;
            break;
        }
        for(Lane &lane:lanes_) {back.add(lane.running);lane.jobs=0;}
        rest=back.first;
    }
    replay={};
    if(skipped)for(unsigned i=0;i<skipped->signals;++i)skipped->signal()[i].timeline->forget();
    GpuJob **last=&rest;
    for(GpuJob *job=rest;job;job=job->next) {
        if(!job->skipped) {
            if(!skipped || job->owner!=skipped->owner)++replay.others;
            else if(job->queue!=skipped->queue)++replay.siblings;
        }
        last=&job->next;
        job->queue->forget();
        for(unsigned i=0;i<job->signals;++i)job->signal()[i].timeline->forget();
    }
    if(rest) {
        *last=pending_.first;
        if(!pending_.first)pending_.last=last;
        pending_.first=rest;
    }
    return skipped;
}
