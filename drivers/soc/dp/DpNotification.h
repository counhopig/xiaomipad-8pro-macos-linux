// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750AdspContract.h>
#include "DpPort.h"

namespace sm8750dp {
// One connector, no replay. A malformed packet or another port must
// never overwrite a valid detach still waiting for the worker.
struct Notification {
    PortEvent event;
    uint32_t sequence = 0;

    bool receive(const Sm8750PortEvent &raw) {
        static_assert(SM8750_PORT_EVENT_MAX == kNotifyBytes);
        auto decoded = decodePortEvent(raw.data, raw.length);
        if (!decoded.valid || decoded.port != 0) return false;
        event = decoded;
        sequence = raw.sequence;
        return true;
    }

    PortState state() const {
        PortState port;
        portStep(port, event);
        return port;
    }
};
}
