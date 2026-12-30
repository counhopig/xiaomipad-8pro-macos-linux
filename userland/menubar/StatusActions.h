/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef STATUS_ACTIONS_H
#define STATUS_ACTIONS_H

#include <stdatomic.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    bool available, shown, automatic, blocked;
} KeyboardState;

static inline bool keyboard_can_toggle(KeyboardState state) {
    return state.available && !state.blocked;
}

// A reply can still report the old visibility while Assistive Control starts.
// Allow the daemon its five-second launch window, then query once before expiry.
typedef enum { KeyboardIdle, KeyboardVisibility, KeyboardMode } KeyboardPending;

static inline bool keyboard_begin(KeyboardState state, KeyboardPending *pending, KeyboardPending action) {
    if (!keyboard_can_toggle(state) || *pending != KeyboardIdle) return false;
    *pending = action;
    return true;
}

static inline bool keyboard_waiting(KeyboardState old, KeyboardState next, KeyboardPending pending) {
    if (!keyboard_can_toggle(next)) return false;
    return (pending == KeyboardVisibility && old.shown == next.shown) ||
           (pending == KeyboardMode && old.automatic == next.automatic);
}

typedef struct {
    KeyboardPending pending, failed;
    unsigned generation;
} KeyboardRequest;

static inline void keyboard_reply(KeyboardRequest *request, KeyboardState old, KeyboardState next) {
    if (!keyboard_waiting(old, next, request->pending)) request->pending = KeyboardIdle;
    if (!keyboard_waiting(old, next, request->failed)) request->failed = KeyboardIdle;
}

static inline bool keyboard_current(const KeyboardRequest *request, unsigned generation) {
    return request->generation == generation && request->pending != KeyboardIdle;
}

static inline bool keyboard_expire(KeyboardRequest *request, unsigned generation) {
    if (!keyboard_current(request, generation)) return false;
    request->failed = request->pending;
    request->pending = KeyboardIdle;
    return true;
}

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
