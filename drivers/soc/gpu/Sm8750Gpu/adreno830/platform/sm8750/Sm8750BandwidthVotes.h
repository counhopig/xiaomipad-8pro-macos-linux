/* SPDX-License-Identifier: MIT */
#ifndef SM8750_BANDWIDTH_VOTES_H
#define SM8750_BANDWIDTH_VOTES_H
#include "Sm8750Bandwidth.h"
#include "Sm8750Rpmh.h"
#include <stdint.h>

struct Sm8750BandwidthRate {
    uint32_t average=0,peak=0;                         /* kB/s: of all channels, of each */
    bool operator==(const Sm8750BandwidthRate &other) const
    {return average==other.average && peak==other.peak;}
};

/* Platform hooks so this class stays header-only and host-testable without linking kernel primitives. */
struct Sm8750BandwidthEnv {
    void *ctx=nullptr;
    uint64_t (*now)(void *ctx)=nullptr;
    uint64_t (*nsToAbs)(void *ctx,uint64_t ns)=nullptr;
    void (*mutexLock)(void *ctx)=nullptr;
    void (*mutexUnlock)(void *ctx)=nullptr;
    uintptr_t (*spinLock)(void *ctx)=nullptr;
    void (*spinUnlock)(void *ctx,uintptr_t state)=nullptr;
    void (*callNow)(void *ctx)=nullptr;
    void (*callDelayed)(void *ctx,uint64_t deadline)=nullptr;
    void (*callCancel)(void *ctx)=nullptr;
    int (*send)(void *ctx,uint32_t average_kbps,uint32_t peak_kbps)=nullptr;
};

/* This processor's vote for the DRAM (Sm8750Bandwidth.h). Until start() it is the boot's. */
class Sm8750BandwidthVotes final {
public:
    enum : uint32_t {
        Channels=Sm8750RpmhDdrChannels,
        LowestPeak=547*4000,                           /* sun.dtsi ddr-freq-table: 547 MHz, 4 bytes wide */
        HighestPeak=4761*4000,
        /* A cluster's rise counts after this: memlat.c dev_data->sample_ms (8 ms on SM8750). */
        WindowMs=8,
        HoldMs=64,                                     /* Linux icc-bwmon.c: lower after 16 windows of 4 ms below the threshold */
    };
    struct Report {Sm8750BandwidthRate sent;uint32_t raised,lowered,failed;bool parked;};

    constexpr Sm8750BandwidthVotes()=default;

    static bool isImmediate(unsigned user)
    {return user==SM8750_BANDWIDTH_DISPLAY || user==SM8750_BANDWIDTH_EXTERNAL || user==SM8750_BANDWIDTH_UNDERRUN;}

    static Sm8750BandwidthRate most(Sm8750BandwidthRate a,Sm8750BandwidthRate b)
    {return {a.average>b.average?a.average:b.average,a.peak>b.peak?a.peak:b.peak};}

    static Sm8750BandwidthRate wanted(const Sm8750BandwidthRate (&of)[SM8750_BANDWIDTH_USERS])
    {
        uint64_t average=0;
        uint32_t peak=LowestPeak;
        for(unsigned user=0;user<SM8750_BANDWIDTH_USERS;++user) {
            average+=of[user].average;
            if(of[user].peak>peak)peak=of[user].peak;
        }
        return {average<UINT32_MAX?uint32_t(average):UINT32_MAX,peak};
    }

    bool active() const {return __atomic_load_n(&state_,__ATOMIC_ACQUIRE)!=Boot;}

    int start(const Sm8750BandwidthEnv &env)
    {
        if(!env.now || !env.nsToAbs || !env.mutexLock || !env.mutexUnlock ||
           !env.spinLock || !env.spinUnlock || !env.callNow || !env.callDelayed ||
           !env.callCancel || !env.send)
            return Sm8750RpmhArgument;
        env_=env;
        window_=env_.nsToAbs(env_.ctx,uint64_t(WindowMs)*1000000);
        hold_=env_.nsToAbs(env_.ctx,uint64_t(HoldMs)*1000000);
        retry_=UINT64_MAX;
        desired_arm_=UINT64_MAX;
        applied_arm_=UINT64_MAX;
        arm_busy_=false;
        arm_dirty_=false;
        deferred_wake_=false;
        deferred_send_=false;
        sent_valid_=false;
        report_={};
        return change(Running);
    }

    Sm8750BandwidthRate needOf(unsigned user) const
    {
        if(user>=SM8750_BANDWIDTH_USERS)return {};
        const uint64_t need=__atomic_load_n(&needs_[user],__ATOMIC_SEQ_CST);
        return {uint32_t(need>>32),uint32_t(need)};
    }

    void need(unsigned user,Sm8750BandwidthRate rate,bool mayWake=true)
    {
        const uint64_t packed=uint64_t(rate.average)<<32|rate.peak;
        if(user>=SM8750_BANDWIDTH_USERS || __atomic_load_n(&needs_[user],__ATOMIC_RELAXED)==packed) {
            if(mayWake && __atomic_load_n(&deferred_wake_,__ATOMIC_ACQUIRE))flushDeferred();
            return;
        }
        __atomic_store_n(&needs_[user],packed,__ATOMIC_SEQ_CST);
        /* change() counts it when it comes before that. */
        if(__atomic_load_n(&state_,__ATOMIC_SEQ_CST)!=Running)return;
        bool send=false;
        bool runArm=false;
        uint64_t armAt=UINT64_MAX;
        const uintptr_t irq=env_.spinLock(env_.ctx);
        const uint64_t now=env_.now(env_.ctx);
        const Sm8750BandwidthRate before=vote_;
        lookLocked(now);                               /* what lasted until now counts, although it ends */
        hearLocked(now,user,rate);
        lookLocked(now);
        const bool voteChanged=!(vote_==before);
        if(mayWake) {
            const bool needSend=voteChanged || __atomic_load_n(&deferred_send_,__ATOMIC_RELAXED);
            __atomic_store_n(&deferred_send_,false,__ATOMIC_RELAXED);
            __atomic_store_n(&deferred_wake_,false,__ATOMIC_RELEASE);
            runArm=scheduleArmLocked(&armAt);
            send=needSend;
        } else {
            const uint64_t wantArm=peekArmDeadlineLocked();
            if(voteChanged)__atomic_store_n(&deferred_send_,true,__ATOMIC_RELAXED);
            if(voteChanged || wantArm!=applied_arm_ || wantArm!=desired_arm_)
                __atomic_store_n(&deferred_wake_,true,__ATOMIC_RELEASE);
        }
        env_.spinUnlock(env_.ctx,irq);
        if(mayWake) {
            if(runArm)flushArm(armAt);
            if(send)env_.callNow(env_.ctx);
        }
    }

    /* Executes any deferred thread_call wake/arm/cancel recorded while mayWake==false. Call from wake-safe context. */
    void flushDeferred()
    {
        if(!__atomic_load_n(&deferred_wake_,__ATOMIC_ACQUIRE) || __atomic_load_n(&state_,__ATOMIC_ACQUIRE)!=Running)return;
        bool send=false;
        bool runArm=false;
        uint64_t armAt=UINT64_MAX;
        const uintptr_t irq=env_.spinLock(env_.ctx);
        if(__atomic_load_n(&deferred_wake_,__ATOMIC_RELAXED) && state_==Running) {
            const Sm8750BandwidthRate before=vote_;
            lookLocked(env_.now(env_.ctx));
            send=!(vote_==before) || __atomic_load_n(&deferred_send_,__ATOMIC_RELAXED);
            __atomic_store_n(&deferred_send_,false,__ATOMIC_RELAXED);
            __atomic_store_n(&deferred_wake_,false,__ATOMIC_RELEASE);
            runArm=scheduleArmLocked(&armAt);
        }
        env_.spinUnlock(env_.ctx,irq);
        if(runArm)flushArm(armAt);
        if(send)env_.callNow(env_.ctx);
    }

    int settle()
    {
        if(__atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Boot)return Sm8750RpmhOk;
        env_.mutexLock(env_.ctx);
        int status=Sm8750RpmhOk;
        for(Sm8750BandwidthRate rate;;) {
            uintptr_t irq=env_.spinLock(env_.ctx);
            const uint64_t now=env_.now(env_.ctx);
            const bool send=nextLocked(now,&rate);
            if(!send || status) {
                retry_=send?now+hold_:UINT64_MAX;
                __atomic_store_n(&deferred_send_,false,__ATOMIC_RELAXED);
                __atomic_store_n(&deferred_wake_,false,__ATOMIC_RELEASE);
                uint64_t armAt=UINT64_MAX;
                const bool runArm=scheduleArmLocked(&armAt);
                env_.spinUnlock(env_.ctx,irq);
                if(runArm)flushArm(armAt);
                env_.mutexUnlock(env_.ctx);
                return status;
            }
            env_.spinUnlock(env_.ctx,irq);
            status=env_.send(env_.ctx,rate.average,rate.peak);
            irq=env_.spinLock(env_.ctx);
            if(status)++report_.failed;
            else {
                if(sent_valid_)++(most(rate,report_.sent)==rate?report_.raised:report_.lowered);
                report_.sent=rate;
            }
            sent_valid_=!status;
            env_.spinUnlock(env_.ctx,irq);
        }
    }

    /* A system sleep. Only what the display scans stays, and with nothing scanned the keepalive votes alone. */
    int park(bool scanning)
    {
        if(__atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Boot)return Sm8750RpmhOk;
        const uintptr_t irq=env_.spinLock(env_.ctx);
        parked_=scanning?most(needOf(SM8750_BANDWIDTH_DISPLAY),{0,LowestPeak}):Sm8750BandwidthRate{};
        env_.spinUnlock(env_.ctx,irq);
        return change(Parked);
    }

    int unpark()
    {
        return __atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Parked?change(Running):int(Sm8750RpmhOk);
    }

    Report report()
    {
        if(__atomic_load_n(&state_,__ATOMIC_ACQUIRE)==Boot)return {};
        const uintptr_t irq=env_.spinLock(env_.ctx);
        Report r=report_;
        r.parked=state_==Parked;
        env_.spinUnlock(env_.ctx,irq);
        return r;
    }

private:
    enum State : uint8_t {Boot,Running,Parked};
    Sm8750BandwidthEnv env_{};
    /* average<<32 | peak. Clusters count with the most until their driver speaks. */
    uint64_t needs_[SM8750_BANDWIDTH_USERS]={0,HighestPeak,HighestPeak,0};
    State state_=Boot;
    Sm8750BandwidthRate heard_[SM8750_BANDWIDTH_USERS]{};
    Sm8750BandwidthRate counted_[SM8750_BANDWIDTH_USERS]{};
    uint64_t rose_[SM8750_BANDWIDTH_USERS]{};          /* since when heard_ > counted_; 0: not rising */
    Sm8750BandwidthRate vote_{},parked_{},high_{};     /* high_: the most counted since low_since_ */
    bool low_=false,sent_valid_=false;                 /* low_: less than vote_ is counted */
    bool arm_busy_=false,arm_dirty_=false;             /* single-owner delayed thread_call transition */
    bool deferred_wake_=false,deferred_send_=false;    /* pending thread_call update from a wake-unsafe call */
    uint64_t low_since_=0,window_=0,hold_=0;
    uint64_t retry_=UINT64_MAX;                        /* retry deadline on failure */
    uint64_t desired_arm_=UINT64_MAX,applied_arm_=UINT64_MAX;
    Report report_{};

    /* Under spinLock: USER's new word. A cluster's burst that ends within WindowMs never counted. */
    void hearLocked(uint64_t now,unsigned user,Sm8750BandwidthRate rate)
    {
        heard_[user]=rate;
        if(isImmediate(user) || most(rate,counted_[user])==counted_[user]) {
            counted_[user]=rate;
            rose_[user]=0;
        } else if(!rose_[user]) {
            rose_[user]=now?now:1;
        }
    }

    /* Under spinLock: what counts by now against what is voted. More at once; less after HoldMs by the most counted since. */
    void lookLocked(uint64_t now)
    {
        for(unsigned user=0;user<SM8750_BANDWIDTH_USERS;++user)
            if(rose_[user] && now>=rose_[user] && now-rose_[user]>=window_) {
                counted_[user]=heard_[user];
                rose_[user]=0;
            }
        if(low_ && now>=low_since_ && now-low_since_>=hold_) {
            vote_=high_;
            low_=false;
        }
        const Sm8750BandwidthRate want=wanted(counted_);
        vote_=most(vote_,want);
        if(want==vote_)low_=false;
        else if(low_)high_=most(high_,want);
        else {low_=true;low_since_=now;high_=want;}
    }

    uint64_t peekArmDeadlineLocked() const
    {
        uint64_t at=retry_;
        if(state_==Running) {
            if(low_ && low_since_+hold_<at)at=low_since_+hold_;
            if(!(most(vote_,wanted(heard_))==vote_))
                for(unsigned user=0;user<SM8750_BANDWIDTH_USERS;++user)
                    if(rose_[user] && rose_[user]+window_<at)at=rose_[user]+window_;
        }
        return at;
    }

    /* Under spinLock: claim single-owner transition for callDelayed/callCancel without invoking them under spinLock. */
    bool scheduleArmLocked(uint64_t *at)
    {
        desired_arm_=peekArmDeadlineLocked();
        if(arm_busy_) {
            arm_dirty_=true;
            return false;
        }
        if(desired_arm_==applied_arm_)return false;
        arm_busy_=true;
        arm_dirty_=false;
        *at=desired_arm_;
        return true;
    }

    /* Outside spinLock and only in wake-safe contexts; strictly serialized by arm_busy_. */
    void flushArm(uint64_t at)
    {
        for(;;) {
            if(at!=applied_arm_) {
                if(at==UINT64_MAX)env_.callCancel(env_.ctx);
                else env_.callDelayed(env_.ctx,at);
            }
            const uintptr_t irq=env_.spinLock(env_.ctx);
            applied_arm_=at;
            if(!arm_dirty_ && desired_arm_==applied_arm_) {
                arm_busy_=false;
                env_.spinUnlock(env_.ctx,irq);
                return;
            }
            arm_dirty_=false;
            at=desired_arm_;
            env_.spinUnlock(env_.ctx,irq);
        }
    }

    bool nextLocked(uint64_t now,Sm8750BandwidthRate *send)
    {
        if(state_==Boot)return false;
        if(state_==Running)lookLocked(now);
        *send=state_==Parked?parked_:vote_;
        return !sent_valid_ || !(*send==report_.sent);
    }

    int change(State state)
    {
        const uintptr_t irq=env_.spinLock(env_.ctx);
        __atomic_store_n(&state_,state,__ATOMIC_SEQ_CST);
        if(state==Running) {
            for(unsigned user=0;user<SM8750_BANDWIDTH_USERS;++user) {
                heard_[user]=counted_[user]=needOf(user);
                rose_[user]=0;
            }
            vote_=wanted(counted_);
            low_=false;
        }
        env_.spinUnlock(env_.ctx,irq);
        return settle();
    }
};
Sm8750BandwidthVotes &Sm8750Bandwidth();
int32_t Sm8750BandwidthStart(const Sm8750RpmhIo *,const Sm8750RpmhResources *);
#endif
