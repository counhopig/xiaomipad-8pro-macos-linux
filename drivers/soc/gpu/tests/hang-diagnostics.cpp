// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the driver's interrupt handoff, snapshot formatter and bounded logger in order.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
using event_t=void *;
static uintptr_t ringLock() {return 0;}
static void ringUnlock(uintptr_t) {}
static uint64_t mach_absolute_time() {return 1;}
static void thread_wakeup(event_t) {}
struct Sink {
    uint8_t cause;
    uint64_t detail;
    void report(uint8_t c,uint64_t d) {cause=c;detail=d;}
};
static struct {Sink recovery;} g830;
#include "diag.inc"

static unsigned failures,checks;
static void check(bool ok,const char *what)
{
    ++checks;
    if(!ok){++failures;std::printf("FAIL %s\n",what);}
}

int main()
{
    static char lines[RingLines][RingBytes];
    boot_progress_gpu_event("disabled");
    check(!gRing.head&&!gRing.drops,"ring disabled");
    gRing.text=lines;
    gRing.head=RingLines;
    boot_progress_gpu_event("full");
    check(gRing.drops==1&&gRing.head==RingLines&&!lines[0][0],"ring full");
    gRing.drops=gRing.head=0;
    const struct {A830FaultKind kind;A830FaultCause cause;} cases[]={
        {A830IrqFaultCpHwError,A830FaultCpHwError},{A830IrqFaultHang,A830FaultHang},
        {A830IrqFaultWatchdog,A830FaultWatchdog},{A830IrqFaultGmu,A830FaultGmu},
        {A830IrqFaultWptr,A830FaultWptrFence},{A830IrqFaultSelfTest,A830FaultSelfTest}
    };
    for(const auto &c:cases) {
        const auto kind=c.kind;
        const bool fatal=kind==A830IrqFaultCpHwError||kind==A830IrqFaultHang;
        for(uint64_t detail:{uint64_t(0),UINT64_MAX}) {
            A830FaultReport r{};
            r.kind=kind;
            r.int_status=kind==A830IrqFaultHang?0x800200u:0x200u;
            r.detail=detail;
            irqDeviceLost(nullptr,&r);
            check(g830.recovery.cause==c.cause,"cause");
            check(g830.recovery.detail==(fatal&&!detail?r.int_status:detail),"trigger/detail");
        }
    }
    native_adreno_note_hang_snapshot(nullptr);
    check(!gRing.head,"null");
    static const char *const names[]={"none","hang detect","CP HW error","watchdog: no progress","GMU fault","GMU watchdog",
                                      "WPTR fence","self-test","slumber","wake","HFI","?"};
    static_assert(sizeof names/sizeof *names==A830FaultCount+1);
    for(unsigned i=0;i<=A830FaultCount;++i) {
        A830HangSnapshot s{};
        s.cause=i;
        s.fence=s.lastSubmitted=s.cpRptr=s.cpWptr=s.ib1Rem=s.ib2Rem=UINT32_MAX;
        s.detail=s.ib1Base=s.ib2Base=s.smmuFar[0]=UINT64_MAX;
        s.pipeHwFault[0]=1;s.pipeIntStatus[0]=2;s.pipeStatus[0]=3;s.pipeProtect[0]=4;
        s.pipeHwFault[1]=5;s.pipeIntStatus[1]=6;s.smmuFsr[0]=7;
        s.rbbmStatus=8;s.rbbmStatus1=9;s.int0Status=10;
        s.cpRlError[1]=0xabcdef01;
        s.ucheClientPf=127;
        gRing.head=gRing.tail=0;
        native_adreno_note_hang_snapshot(&s);
        check(gRing.head==3&&!gRing.drops,"record count");
        check(std::string(lines[0])==std::string("gpu hang snapshot 1/3: ")+names[i]+
              " (detail 0xffffffffffffffff), fence 4294967295 of 4294967295, RBBM 00000008/00000009 INT0 0000000a, CX off GX off",
              "cause and power states");
        check(std::string(lines[1])=="gpu hang snapshot 2/3: RPTR 4294967295 WPTR 4294967295, BR IB1 0xffffffffffffffff+4294967295"
              " IB2 0xffffffffffffffff+4294967295, RL error 00000000 abcdef01","pointers and RL error");
        check(std::string(lines[2])=="gpu hang snapshot 3/3: BR hw 00000001 int 00000002 pipe 00000003 prot 00000004"
              " BV hw 00000005 int 00000006 FSR 00000007 FAR 0xffffffffffffffff UCHE client 127","banks and UCHE");
        if(i==A830FaultWatchdog)for(unsigned j=0;j<3;j++)std::printf("size=%zu %s\n",std::strlen(lines[j]),lines[j]);
    }
    A830HangSnapshot s{};
    s.smmuFar[0]=0x123456789abcdull;
    gRing.head=0;
    native_adreno_note_hang_snapshot(&s);
    std::puts(lines[2]);
    check(std::string(lines[2]).ends_with("UCHE client 0"),"zero client");
    std::printf("diagnostics checks=%u failures=%u\n",checks,failures);
    return !!failures;
}
