// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Sm8750AdspContract.h>
#include "piano/PianoDp/DpPort.h"

namespace sm8750dp {
// One connector, no replay. A malformed packet or another port must
// never overwrite a valid detach still waiting for the worker.
struct Notification {
    pianodp::PortEvent event;
    uint32_t sequence = 0;

    bool receive(const Sm8750PortEvent &raw) {
        static_assert(SM8750_PORT_EVENT_MAX == pianodp::kNotifyBytes);
        auto decoded = pianodp::decodePortEvent(raw.data, raw.length);
        if (!decoded.valid || decoded.port != 0) return false;
        event = decoded;
        sequence = raw.sequence;
        return true;
    }

    pianodp::PortState state() const {
        pianodp::PortState port;
        pianodp::portStep(port, event);
        return port;
    }
};
}
