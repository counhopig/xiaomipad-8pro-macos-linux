// SPDX-License-Identifier: BSD-2-Clause-Patent
// Owned notification port lifecycle for Sm8750AudioUserClient.
// Pure C++17 (no IOKit or STL headers) so host tests verify concurrent
// register, send, close, and free interleaving under ASan+UBSan.
#pragma once
#include <stdint.h>

namespace sm8750audio {

// All methods MUST execute while holding the owning user client's leaf
// notificationLock. Any non-null port returned in SwapResult::toRelease or
// close() MUST be released AFTER unlocking so releaseNotificationPort() is
// never called under the lock and each port is released strictly once.
// Uses Port{} as the null sentinel so both XNU's pointer-typed kernel
// mach_port_t (ipc_port_t) and host integer mach_port_t compile cleanly.
template <typename Port, typename RefCon = uint64_t>
class NotificationPortSlot {
public:
    struct SwapResult {
        bool accepted = false;
        Port toRelease{};
    };

    SwapResult set(Port port, RefCon refCon) {
        if (closing_) return {false, port};
        const Port old = port_;
        port_ = port;
        refCon_ = (port != Port{}) ? refCon : RefCon{};
        return {true, old};
    }

    Port close() {
        closing_ = true;
        const Port old = port_;
        port_ = Port{};
        refCon_ = RefCon{};
        return old;
    }

    template <typename Fn>
    bool withActive(Fn &&fn) const {
        if (closing_ || port_ == Port{}) return false;
        fn(port_, refCon_);
        return true;
    }

    bool closing() const { return closing_; }

private:
    Port port_{};
    RefCon refCon_{};
    bool closing_ = false;
};

}  // namespace sm8750audio
