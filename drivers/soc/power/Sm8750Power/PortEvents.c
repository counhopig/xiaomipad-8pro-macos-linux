/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The USB-C port events' fan-out (PortEvents.h). A slot is claimed with a compare-and-swap on the claimed word, filled, and only then
 * published in the ready word (release); delivery reads the ready word (acquire) and calls each ready slot's client. Slots are never
 * freed: a client registers for the rest of the boot (kexts do not unload natively). */
#include "PortEvents.h"

typedef struct {
    Sm8750PortClient client;
    void *context;
} PortSlot;

static PortSlot gSlots[SM8750_PORT_CLIENTS];
static uint32_t gClaimed, gReady, gSeen;

/* Single writer (Power). Publish before sampling ready so a racing subscriber
 * gets the event in its snapshot or callback, possibly both. No callback under
 * a lock, and no concurrent plain accesses to the payload. */
static uint32_t gVersion;
static Sm8750PortEvent gLatest;

int sm8750_port_snapshot(Sm8750PortEvent *event)
{
    if (!event) return 0;
    for (;;) {
        uint32_t version = __atomic_load_n(&gVersion, __ATOMIC_SEQ_CST);
        if (version & 1) continue;
        event->sequence = __atomic_load_n(&gLatest.sequence, __ATOMIC_SEQ_CST);
        event->length = __atomic_load_n(&gLatest.length, __ATOMIC_SEQ_CST);
        for (unsigned i = 0; i < SM8750_PORT_EVENT_MAX; ++i)
            event->data[i] = __atomic_load_n(&gLatest.data[i], __ATOMIC_SEQ_CST);
        if (version == __atomic_load_n(&gVersion, __ATOMIC_SEQ_CST)) return event->length != 0;
    }
}

int sm8750_port_events(const Sm8750PortClient *client, void *context)
{
    if (!client || !client->event) return -2;
    for (unsigned i = 0; i < SM8750_PORT_CLIENTS; i++) {
        const uint32_t bit = 1u << i;
        uint32_t claimed = __atomic_load_n(&gClaimed, __ATOMIC_ACQUIRE);
        while (!(claimed & bit)) {
            if (__atomic_compare_exchange_n(&gClaimed, &claimed, claimed | bit, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                gSlots[i].client = *client;
                gSlots[i].context = context;
                __atomic_fetch_or(&gReady, bit, __ATOMIC_SEQ_CST);
                return (int)i;
            }
        }
    }
    return -1;
}

uint32_t sm8750_port_seen(void)
{
    return __atomic_load_n(&gSeen, __ATOMIC_ACQUIRE);
}

unsigned sm8750_port_publish(const uint8_t *data, uint32_t length)
{
    const uint32_t sequence = __atomic_add_fetch(&gSeen, 1u, __ATOMIC_ACQ_REL);
    if (!data) return 0;
    Sm8750PortEvent event;
    event.sequence = sequence;
    event.length = length;
    const uint32_t keep = length < SM8750_PORT_EVENT_MAX ? length : SM8750_PORT_EVENT_MAX;
    for (uint32_t i = 0; i < SM8750_PORT_EVENT_MAX; i++) event.data[i] = i < keep ? data[i] : 0;
    if (length == SM8750_PORT_EVENT_MAX && data[0] == 0x0c && data[1] == 0x80 && !data[2] && !data[3] &&
        data[4] == 2 && !data[5] && !data[6] && !data[7] && data[8] == 0x16 && !data[9] && !data[12]) {
        __atomic_add_fetch(&gVersion, 1u, __ATOMIC_SEQ_CST);
        __atomic_store_n(&gLatest.sequence, sequence, __ATOMIC_SEQ_CST);
        __atomic_store_n(&gLatest.length, length, __ATOMIC_SEQ_CST);
        for (unsigned i = 0; i < SM8750_PORT_EVENT_MAX; ++i) __atomic_store_n(&gLatest.data[i], data[i], __ATOMIC_SEQ_CST);
        __atomic_add_fetch(&gVersion, 1u, __ATOMIC_SEQ_CST);
    }
    const uint32_t ready = __atomic_load_n(&gReady, __ATOMIC_SEQ_CST);
    unsigned called = 0;
    for (unsigned i = 0; i < SM8750_PORT_CLIENTS; i++) {
        if (!(ready & (1u << i))) continue;
        gSlots[i].client.event(gSlots[i].context, &event);
        called++;
    }
    return called;
}

#ifdef SM8750_PORT_EVENTS_TEST
void sm8750_port_reset_for_test(void)
{
    for (unsigned i = 0; i < SM8750_PORT_CLIENTS; i++) {
        gSlots[i].client.event = 0;
        gSlots[i].context = 0;
    }
    __atomic_store_n(&gReady, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gClaimed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gSeen, 0u, __ATOMIC_RELEASE);
    gLatest.length = 0;
}
#endif
