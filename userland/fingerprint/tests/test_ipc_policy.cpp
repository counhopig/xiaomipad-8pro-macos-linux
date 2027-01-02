// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR 18 @ e28f14af (see NOTICE)
#include "piano_fp_db.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <unistd.h>

static constexpr uid_t owner = 501;
static constexpr uid_t other = 502;
static constexpr uid_t root = 0;

static void permissions() {
    FpRequest req{};
    req.version = FP_VERSION;
    for (unsigned action = FP_PING; action <= FP_BIO_UNLOCK; ++action) {
        req.action = action;
        bool privileged = action == FP_SUDO_CHECK || action == FP_SUDO_VERIFY || action == FP_LOCK_VERIFY;
        req.uid = privileged ? owner : 0;
        req.fid = (action == FP_DELETE || action == FP_RENAME) ? 1 : 0;
        std::memset(req.name, 0, sizeof(req.name));
        if (action == FP_RENAME) std::strcpy(req.name, "Index");
        bool root_allowed = privileged || action == FP_PING || action == FP_STATUS ||
            action == FP_INIT || action == FP_PROBE_IRQ || action == FP_CANCEL;
        assert(fp_authorize(&req, other, owner) == FP_DENIED);
        assert((fp_authorize(&req, owner, owner) == FP_SUCCESS) == !privileged);
        assert((fp_authorize(&req, root, owner) == FP_SUCCESS) == root_allowed);
        assert(fp_authorize(&req, owner, 0) == FP_DENIED);
    }
    req.action = FP_SUDO_VERIFY;
    req.uid = other;
    assert(fp_authorize(&req, root, owner) == FP_DENIED);
    req.action = FP_LOCK_VERIFY;
    assert(fp_authorize(&req, root, owner) == FP_DENIED);
    req.uid = owner;
    req.fid = 1;
    assert(fp_authorize(&req, root, owner) == FP_INVALID);
    req.fid = 0;
    req.value = 1;
    assert(fp_authorize(&req, root, owner) == FP_INVALID);
    req.value = 2;
    assert(fp_authorize(&req, root, owner) == FP_INVALID);
    req.value = 0;
    std::strcpy(req.name, "Index");
    assert(fp_authorize(&req, root, owner) == FP_INVALID);
    assert(fp_cancel_allowed(owner, owner, true));
    assert(!fp_cancel_allowed(other, owner, true));
    assert(!fp_cancel_allowed(owner, owner, false));
}
static void peer_policy() {
    // Only the installed piano-lock-agent in a local GUI session may send FP_LOCK_EVENT.
    assert(fp_peer_policy_allows(FP_LOCK_EVENT, true, true, false));
    assert(fp_peer_policy_allows(FP_LOCK_EVENT, true, true, true));
    assert(!fp_peer_policy_allows(FP_LOCK_EVENT, true, false, false));
    assert(!fp_peer_policy_allows(FP_LOCK_EVENT, false, true, false));
    assert(!fp_peer_policy_allows(FP_LOCK_EVENT, false, false, true));

    // Management and interactive verify require an unlocked local GUI session.
    for (FpAction act : {FP_ENROLL, FP_VERIFY, FP_DELETE, FP_DELETE_ALL, FP_RENAME,
                         FP_SUDO_SET, FP_LOCK_SET, FP_LIST, FP_SUMMARY, FP_SUDO_VERIFY}) {
        assert(fp_peer_policy_allows(act, true, false, false));
        assert(!fp_peer_policy_allows(act, false, false, false));
        assert(!fp_peer_policy_allows(act, true, false, true));
        assert(!fp_peer_policy_allows(act, false, false, true));
    }

    assert(fp_peer_policy_allows(FP_BIO_UNLOCK, true, false, true));
    assert(fp_peer_policy_allows(FP_BIO_UNLOCK, true, true, true));
    assert(!fp_peer_policy_allows(FP_BIO_UNLOCK, true, false, false));
    assert(!fp_peer_policy_allows(FP_BIO_UNLOCK, false, true, true));
    assert(fp_peer_policy_allows(FP_LOCK_VERIFY, true, false, true));
    assert(!fp_peer_policy_allows(FP_LOCK_VERIFY, true, false, false));
    for (FpAction act : {FP_PING, FP_STATUS, FP_INIT, FP_PROBE_IRQ, FP_LIST, FP_CANCEL,
                         FP_SUDO_CHECK, FP_SUDO_VERIFY, FP_LOCK_VERIFY}) {
        assert(!fp_peer_policy_allows(act, false, false, true));
    }
}
static void framing() {
    FpRequest req{};
    req.version = FP_VERSION;
    req.action = FP_ENROLL;
    std::strcpy(req.name, "拇指");
    assert(fp_authorize(&req, owner, owner) == FP_SUCCESS);
    req.uid = owner;
    assert(fp_authorize(&req, owner, owner) == FP_INVALID);
    req.uid = 0;
    req.action = FP_DELETE;
    assert(fp_authorize(&req, owner, owner) == FP_INVALID);
    std::memset(req.name, 'a', sizeof(req.name));
    assert(!fp_name_valid(req.name));
    std::memset(req.name, 0, sizeof(req.name));
    req.name[1] = 'a';
    assert(!fp_name_valid(req.name));
    for (const char *bad : {"\xc0\x80", "\xe2\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\n", "\xe2\x80\xae"}) {
        std::memset(req.name, 0, sizeof(req.name));
        std::strcpy(req.name, bad);
        assert(!fp_name_valid(req.name));
    }
    req = {};
    req.action = FP_STATUS;
    assert(fp_authorize(&req, owner, owner) == FP_INVALID);
    req.version = FP_VERSION;
    req.action = 0xffffffff;
    assert(fp_authorize(&req, owner, owner) == FP_INVALID);
    req.action = FP_LOCK_EVENT;
    req.value = 2;
    assert(fp_authorize(&req, owner, owner) == FP_INVALID);
}
int main() {
    assert(fp_agent_owner(owner, owner, owner, true));
    assert(!fp_agent_owner(other, other, owner, true));
    assert(!fp_agent_owner(owner, other, owner, true));
    assert(!fp_agent_owner(owner, owner, owner, false));
    assert(!fp_agent_owner(0, 0, 0, true));
    assert(!fp_agent_owner(499, 499, 499, true));
    permissions();
    peer_policy();
    framing();
    std::puts("PASS test_ipc_policy");
}
