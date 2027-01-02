// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <MesaWire.h>

namespace pianofp {

// Allocation-free bounded FIFO ticket queue for MCDataMessaging pull payloads
// (cmd 0x2b RequestMessageData). Payload bytes live in fixed slots and are
// wiped on pop, pull, drop, expiry, cancel, and destruction.
// Default 32 x 4096 B occupies ~130 KiB: allocate as an object member or on
// the heap, never on the 16 KiB XNU kernel stack.
// Callers serialize access externally.
template<size_t Capacity = 32, size_t MaxPayload = 4096>
class PianoMesaQueue {
    static_assert(Capacity > 0 && Capacity <= 255, "Capacity must fit in uint8_t indices");
    static_assert(MaxPayload > mesawire::kMcInlineMaxPayload, "MaxPayload must exceed inline limit");

public:
    enum class OverflowPolicy : uint8_t {
        RejectNew,
        DropOldest,
    };

    explicit PianoMesaQueue(OverflowPolicy policy = OverflowPolicy::RejectNew, uint64_t initialTicket = 1)
        : policy_(policy), nextTicket_(initialTicket ? initialTicket : 1u) {}

    ~PianoMesaQueue() { cancel(); }

    PianoMesaQueue(const PianoMesaQueue &) = delete;
    PianoMesaQueue &operator=(const PianoMesaQueue &) = delete;
    PianoMesaQueue(PianoMesaQueue &&) = delete;
    PianoMesaQueue &operator=(PianoMesaQueue &&) = delete;

    size_t count() const { return count_; }
    size_t capacity() const { return Capacity; }
    size_t dropped() const { return dropped_; }
    size_t expired() const { return expired_; }
    bool empty() const { return count_ == 0; }
    bool full() const { return count_ == Capacity; }
    OverflowPolicy policy() const { return policy_; }

    // Named push/pop to avoid colliding with XNU <kern/queue.h> enqueue/dequeue macros.
    bool push(uint32_t type, uint32_t version, uint64_t timestampNs, uint64_t ordinal,
                 const uint8_t *data, size_t len, mesawire::McMessageHeader &outHeader) {
        outHeader = {};
        if (!data || !mesawire::isValidNotifyCode(type) ||
            !mesawire::requiresTicket(len) || len > MaxPayload) {
            return false;
        }
        if (count_ == Capacity) {
            if (policy_ == OverflowPolicy::RejectNew) {
                ++dropped_;
                return false;
            }
            dropOldest();
        }
        const uint8_t slotIdx = findFreeSlot();
        if (slotIdx == kNoSlot) return false;
        const uint64_t ticket = nextTicketId();
        Slot &slot = slots_[slotIdx];
        slot.used = true;
        slot.ticket = ticket;
        slot.type = type;
        slot.version = version;
        slot.timestampNs = timestampNs;
        slot.ordinal = ordinal;
        slot.length = len;
        memcpy(slot.payload, data, len);

        order_[(head_ + count_) % Capacity] = slotIdx;
        ++count_;

        outHeader.ticket = ticket;
        outHeader.type = type;
        outHeader.version = version;
        outHeader.timestamp = timestampNs;
        outHeader.ordinal = ordinal;
        outHeader.dataLength = uint64_t(len);
        return true;
    }

    // Pops the oldest FIFO payload, writes it into outBuf, and wipes its slot.
    bool pop(uint8_t *outBuf, size_t outCap, size_t &outLen, uint64_t *outTicket = nullptr) {
        outLen = 0;
        if (outTicket) *outTicket = 0;
        if (!outBuf || count_ == 0) return false;
        const uint8_t slotIdx = order_[head_];
        Slot &slot = slots_[slotIdx];
        if (outCap < slot.length) {
            outLen = slot.length;
            return false;
        }
        memcpy(outBuf, slot.payload, slot.length);
        outLen = slot.length;
        if (outTicket) *outTicket = slot.ticket;
        wipeSlot(slot);
        order_[head_] = 0;
        head_ = (head_ + 1u) % Capacity;
        --count_;
        return true;
    }

    // cmd 0x2b RequestMessageData pull lookup by nonzero ticket ID.
    // On short outCap, writes required length to outLen and leaves the slot intact.
    bool pull(uint64_t ticket, uint8_t *outBuf, size_t outCap, size_t &outLen,
              uint64_t nowNs = 0, uint64_t ttlNs = 0) {
        outLen = 0;
        if (ttlNs > 0) expire(nowNs, ttlNs);
        if (ticket == 0 || !outBuf) return false;
        for (size_t pos = 0; pos < count_; ++pos) {
            const size_t ringIdx = (head_ + pos) % Capacity;
            const uint8_t slotIdx = order_[ringIdx];
            Slot &slot = slots_[slotIdx];
            if (slot.used && slot.ticket == ticket) {
                if (outCap < slot.length) {
                    outLen = slot.length;
                    return false;
                }
                memcpy(outBuf, slot.payload, slot.length);
                outLen = slot.length;
                wipeSlot(slot);
                removeOrderAt(pos);
                return true;
            }
        }
        return false;
    }

    size_t expire(uint64_t nowNs, uint64_t ttlNs) {
        size_t removed = 0;
        size_t writePos = 0;
        for (size_t pos = 0; pos < count_; ++pos) {
            const uint8_t slotIdx = order_[(head_ + pos) % Capacity];
            Slot &slot = slots_[slotIdx];
            if (slot.used && nowNs >= slot.timestampNs && (nowNs - slot.timestampNs) >= ttlNs) {
                wipeSlot(slot);
                ++removed;
                ++expired_;
            } else {
                order_[(head_ + writePos) % Capacity] = slotIdx;
                ++writePos;
            }
        }
        for (size_t pos = writePos; pos < count_; ++pos) {
            order_[(head_ + pos) % Capacity] = 0;
        }
        count_ = writePos;
        if (count_ == 0) head_ = 0;
        return removed;
    }

    // Cancels and wipes every buffered payload while keeping ticket IDs monotonic.
    void cancel() {
        for (size_t i = 0; i < Capacity; ++i) {
            wipeSlot(slots_[i]);
            order_[i] = 0;
        }
        head_ = 0;
        count_ = 0;
    }

private:
    static constexpr uint8_t kNoSlot = 0xffu;

    struct Slot {
        bool used = false;
        uint64_t ticket = 0;
        uint32_t type = 0;
        uint32_t version = 0;
        uint64_t timestampNs = 0;
        uint64_t ordinal = 0;
        size_t length = 0;
        uint8_t payload[MaxPayload] = {};
    };

    static void wipeSlot(Slot &slot) {
        mesawire::wipe(&slot, sizeof(slot));
    }

    bool containsTicket(uint64_t ticket) const {
        for (size_t pos = 0; pos < count_; ++pos) {
            const Slot &slot = slots_[order_[(head_ + pos) % Capacity]];
            if (slot.used && slot.ticket == ticket) return true;
        }
        return false;
    }

    uint64_t nextTicketId() {
        for (;;) {
            if (nextTicket_ == 0) nextTicket_ = 1u;
            const uint64_t candidate = nextTicket_++;
            if (!containsTicket(candidate)) return candidate;
        }
    }

    uint8_t findFreeSlot() const {
        for (size_t i = 0; i < Capacity; ++i) {
            if (!slots_[i].used) return uint8_t(i);
        }
        return kNoSlot;
    }

    void dropOldest() {
        const uint8_t slotIdx = order_[head_];
        wipeSlot(slots_[slotIdx]);
        order_[head_] = 0;
        head_ = (head_ + 1u) % Capacity;
        --count_;
        ++dropped_;
    }

    void removeOrderAt(size_t pos) {
        for (size_t i = pos; i + 1u < count_; ++i) {
            order_[(head_ + i) % Capacity] = order_[(head_ + i + 1u) % Capacity];
        }
        order_[(head_ + count_ - 1u) % Capacity] = 0;
        --count_;
        if (count_ == 0) head_ = 0;
    }

    OverflowPolicy policy_;
    uint64_t nextTicket_;
    size_t head_ = 0;
    size_t count_ = 0;
    size_t dropped_ = 0;
    size_t expired_ = 0;
    uint8_t order_[Capacity] = {};
    Slot slots_[Capacity] = {};
};

} // namespace pianofp
