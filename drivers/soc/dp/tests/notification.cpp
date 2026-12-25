// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "DpNotification.h"
#include "PortEvents.h"
#include "UsbcPan.h"

int main() {
    sm8750dp::Notification last;
    unsigned accepted = 0, usb = 0;
    struct Client { sm8750dp::Notification &last; unsigned &accepted; } client{last,accepted};
    const Sm8750PortClient watcher = {[](void *ctx, const Sm8750PortEvent *event) {
        auto &c = *static_cast<Client *>(ctx);
        if (c.last.receive(*event)) ++c.accepted;
    }};
    const Sm8750PortClient host = {[](void *ctx, const Sm8750PortEvent *) {
        ++*static_cast<unsigned *>(ctx);
    }};
    uint8_t frame[33] = {0x0c,0x80,0,0,2,0,0,0,0x16,0,1,0xff};
    UsbcPanState pan{};
    auto submit = [&](unsigned bytes) {
        if (usbc_pan_receive(&pan,frame,bytes)==UsbcPanNotified) {
            assert(pan.pending);
            assert(sm8750_port_publish(frame,bytes)==2);
            assert(pan.pending);
            pan = {};
        }
    };
    assert(sm8750_port_publish(frame,32)==0);
    assert(sm8750_port_events(&host,&usb)>=0);
    assert(sm8750_port_events(&watcher,&client)>=0);
    assert(!last.event.valid);
    // Reject non-type-2 PMIC GLINK packets (only type 2 is a notification).
    for (int type : {0, 1, 3}) {
        frame[4] = uint8_t(type); frame[13] = 0; frame[14] = 2; frame[20] = 3 | 0x40;
        assert(!sm8750dp::decodePortEvent(frame, 32).valid);
        submit(32);
        assert(!last.event.valid && accepted == 0);
    }
    frame[4] = 2;
    for (unsigned flip=0; flip<=2; ++flip)
        for (unsigned mux=0; mux<=4; ++mux) for (unsigned pin=0; pin<=7; ++pin) {
            frame[13]=flip; frame[14]=mux; frame[20]=pin|0x40;
            submit(32);
            auto state = last.state();
            bool four = (pin==3 || pin==5) && mux==2;
            bool two = (pin==4 || pin==6) && mux==3;
            unsigned lanes = flip>1 ? 0 : four ? 4 : two ? 2 : 0;
            assert(state.dp==(mux!=0) && state.hpd==state.dp && state.orientation==flip);
            assert(sm8750dp::plugPlan(state).lanes==lanes);
            assert(last.sequence==sm8750_port_seen());
        }
    frame[13]=1; frame[14]=2; frame[20]=3;
    submit(32);
    assert(!last.state().hpd && sm8750dp::plugPlan(last.state()).lanes==4);
    frame[20]|=0x40;
    submit(32);
    assert(last.state().hpd);
    frame[14]=0;
    submit(32);
    auto detached = last.sequence;
    assert(!last.state().hpd && !last.state().attached);
    frame[14]=2;
    submit(13); submit(31); submit(33);
    frame[12]=1; submit(32);
    frame[12]=2; submit(32);
    frame[12]=0; frame[8]=0x17; submit(32);
    // A type-1 response frame with owner 0x800c and opcode 0x16 must not overwrite detach.
    const unsigned acceptedBeforeBadType = accepted;
    frame[8]=0x16; frame[4]=1; frame[14]=2; frame[20]=3|0x40;
    submit(32);
    assert(accepted==acceptedBeforeBadType && last.sequence==detached && !last.state().attached);
    frame[4]=2;
    assert(usb==accepted+7 && last.sequence==detached && !last.state().attached);
    frame[8]=0x16; frame[10]=0;
    submit(32);
    assert(last.state().attached && !last.state().dp && !last.state().hpd);
    assert(!sm8750dp::plugPlan(last.state()).lanes);
    printf("DP notifications: %u accepted, %u delivered to USB host\n",accepted,usb);
}
