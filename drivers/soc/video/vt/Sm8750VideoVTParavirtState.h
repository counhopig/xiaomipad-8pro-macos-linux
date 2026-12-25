// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure helpers enforcing paired queue/queueMap and send/sendMap state,
// accurate registerNotificationPort() status propagation, and overlap-safe
// UUID removal in Sm8750VideoVTParavirt.cpp.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace sm8750video::vtparavirt {

// Allocates and maps the shared data queue into locals and commits both only
// after mapping succeeds so queue != nullptr <=> queueMap != nullptr holds.
// publishPair(commit) runs the pointer publish (e.g. under sendLock) so
// concurrent readers holding only sendLock observe a consistent pair without
// holding sendLock across allocation, mapping, or release.
template<typename Queue, typename Map, typename AllocQueue, typename MapQueue,
         typename ReleaseQueue, typename ReleaseMap, typename PublishPair>
bool ensureQueuePair(Queue *&queue, Map *&queueMap,
                     AllocQueue &&allocQueue, MapQueue &&mapQueue,
                     ReleaseQueue &&releaseQueue, ReleaseMap &&releaseMap,
                     PublishPair &&publishPair,
                     volatile uint32_t &failStep)
{
    if (queue && queueMap) return true;
    Queue *newQueue = allocQueue();
    if (!newQueue) {
        __atomic_store_n(&failStep, 1u, __ATOMIC_RELAXED);
        return false;
    }
    Map *newQueueMap = mapQueue(newQueue);
    if (!newQueueMap) {
        releaseQueue(newQueue);
        __atomic_store_n(&failStep, 2u, __ATOMIC_RELAXED);
        return false;
    }
    Queue *oldQueue = nullptr;
    Map *oldMap = nullptr;
    publishPair([&] {
        oldQueue = queue;
        oldMap = queueMap;
        queue = newQueue;
        queueMap = newQueueMap;
    });
    if (oldMap) releaseMap(oldMap);
    if (oldQueue) releaseQueue(oldQueue);
    return true;
}

// Allocates and maps the send buffer into locals and commits send, sendMap,
// and capacity together only after mapping succeeds.
template<typename Desc, typename Map, typename AllocDesc, typename MapDesc,
         typename ReleaseDesc, typename ReleaseMap>
bool ensureSendPair(Desc *&send, Map *&sendMap, uint64_t &capacity, uint64_t size,
                    AllocDesc &&allocDesc, MapDesc &&mapDesc,
                    ReleaseDesc &&releaseDesc, ReleaseMap &&releaseMap,
                    volatile uint32_t &failStep)
{
    if (send && sendMap && size <= capacity) return true;
    Desc *newSend = allocDesc(size);
    Map *newSendMap = newSend ? mapDesc(newSend) : nullptr;
    if (!newSendMap) {
        __atomic_store_n(&failStep, newSend ? 4u : 3u, __ATOMIC_RELAXED);
        if (newSend) releaseDesc(newSend);
        return false;
    }
    if (sendMap) releaseMap(sendMap);
    if (send) releaseDesc(send);
    send = newSend;
    sendMap = newSendMap;
    capacity = size;
    return true;
}

// Calls ensureBuffers() only when the queue/map pair is incomplete, and only
// binds the notification port when buffer setup succeeded and both are valid.
template<typename Queue, typename Map, typename EnsureBuffers, typename SetPort>
int registerPort(Queue *const &queue, Map *const &queueMap,
                 EnsureBuffers &&ensureBuffers, SetPort &&setPort,
                 int okStatus, int notReadyStatus)
{
    int result = okStatus;
    if (!queue || !queueMap) {
        result = ensureBuffers();
    }
    if (result == okStatus && queue && queueMap) {
        setPort(queue);
        return okStatus;
    }
    return result == okStatus ? notReadyStatus : result;
}

// Removes a 16-byte UUID from uuids[0..uuidCount) without self-overlapping memcpy.
inline bool removeUuid(uint8_t (&uuids)[32][16], unsigned &uuidCount, const uint8_t target[16])
{
    unsigned found = uuidCount;
    for (unsigned i = 0; i < uuidCount; ++i) {
        if (!memcmp(uuids[i], target, 16)) {
            found = i;
            break;
        }
    }
    if (found == uuidCount) return false;
    if (found != --uuidCount) memcpy(uuids[found], uuids[uuidCount], 16);
    return true;
}

} // namespace sm8750video::vtparavirt
