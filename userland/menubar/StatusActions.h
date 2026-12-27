/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STATUS_ACTIONS_H
#define STATUS_ACTIONS_H

#include <stdatomic.h>
#include <stdint.h>
#include <stdbool.h>

/* The UI owns two independent generations (charge and boot). A queued
 * operation captures only an immutable ticket. The collector must validate
 * it after any blocking lookup and immediately before each side effect. */
typedef atomic_uint_fast64_t ActionGate;
typedef struct {
    const ActionGate *gate;
    uint64_t generation;
    double deadline;
} ActionTicket;

static inline void action_cancel(ActionGate *gate) {
    atomic_fetch_add(gate, 1);
}

static inline ActionTicket action_begin(ActionGate *gate, double now) {
    /* Two full 5 s gauge periods (PianoPower.cpp, kDirectGaugePeriodMs).
     * Apply the same queue lifetime to a confirmed interactive restart. */
    return (ActionTicket){gate, atomic_fetch_add(gate, 1) + 1, now + 10};
}

static inline bool action_current(ActionTicket ticket) {
    return ticket.gate && atomic_load(ticket.gate) == ticket.generation;
}

static inline bool action_allowed(ActionTicket ticket, double now) {
    return now < ticket.deadline && action_current(ticket);
}

static inline bool mailbox_current(uint64_t epoch, uint64_t request,
                                   uint64_t liveEpoch, uint64_t latest) {
    return epoch == liveEpoch && request == latest;
}

#endif
