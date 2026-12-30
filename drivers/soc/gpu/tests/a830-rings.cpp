/* SPDX-License-Identifier: MIT */
#include "GpuRig.h"
#include <chrono>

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
    HostShutdown();
    return failures!=0;
}
