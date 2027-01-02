// SPDX-License-Identifier: BSD-2-Clause-Patent
void testDispatch() {
    static_assert(sizeof(PianoFpBioRequest) == 16 && PIANO_FP_ABI_VERSION == 2);
    PianoFingerprint d;
    auto &q = d.qtee_;
    auto &client = d.client;
    client.service_ = &d;
    auto rpc = [&](unsigned selector, void *in, unsigned n, void *out, unsigned m) {
        IOExternalMethodArguments args{};
        args.structureInput = in;
        args.structureInputSize = n;
        args.structureOutput = out;
        args.structureOutputSize = m;
        auto result = client.externalMethod(selector, &args, nullptr, nullptr, nullptr);
        if (selector == PianoFpSendRequest && result == kIOReturnSuccess) assert(args.structureOutputSize == m);
        return result;
    };
    PianoFpBioRequest req{123, 42, 501};
    auto arm = [&] { return rpc(PianoFpArmBioUnlock, &req, sizeof(req), nullptr, 0); };
    assert(arm() == kIOReturnNotPrivileged);
    client.root = true;
    for (unsigned size : {15u, 17u}) assert(rpc(10, &req, size, nullptr, 0) == kIOReturnBadArgument);
    assert(rpc(10, &req, sizeof(req), nullptr, 1) == kIOReturnBadArgument);
    assert(arm() == kIOReturnNotReady);
    d.applyPower(true);
    assert(arm() == kIOReturnUnsupported);
    auto send = [&](uint32_t cmd, unsigned bytes = sizeof(PianoFpSendResponse)) {
        std::vector<uint8_t> p(w::goodixPayloadSize(cmd));
        if (cmd == PianoFpIdentify) w::put64(p.data() + 0x70, req.challenge);
        if (cmd == PianoFpDbSave) w::put32(p.data() + 0x70, req.fid);
        PianoFpSendRequestData in{uintptr_t(p.data()), uintptr_t(p.data()), 0, cmd, uint32_t(p.size())};
        PianoFpSendResponse out{};
        assert(rpc(PianoFpSendRequest, &in, sizeof(in), &out, bytes) == kIOReturnSuccess);
        assert(bool(out.qtee.scmStatus) == q.failed);
        if (!q.failed) assert(out.commandStatus == q.error && p[0] == q.stale);
        return out.bindingStatus;
    };
    send(PianoFpIdentify, 96);
    assert(d.bio_.stage == Bio::Idle && send(PianoFpDbSave) == PianoFpBindingNone);
    d.mesa_ = true;
    auto irq = [&] { send(PianoFpServiceIrq); };
    auto match = [&] {
        send(PianoFpIdentify);
        q.error = 1045;
        irq();
        q.error = q.fid = 0;
        irq();
        q.fid = 42;
        irq();
        send(PianoFpCancel);
        assert(d.bio_.stage == Bio::Matched && d.expiry_ == nowMs() + Bio::kReceiptMs);
    };
    match();
    assert(arm() == kIOReturnSuccess && arm() == kIOReturnNotPermitted && unlocks == 1);
    for (int failure : {1006, 1064, -1, -2}) {
        send(PianoFpIdentify);
        q.failed = failure == -1;
        q.stale = failure == -2;
        q.error = failure > 0 ? failure : 0;
        irq();
        q.failed = q.stale = false;
        q.error = 0;
        irq();
        assert(arm() == kIOReturnNotPermitted);
    }
    match();
    sm8750irq::clockMs = d.expiry_;
    d.expireReceipt(&d, nullptr);
    assert(d.bio_.stage == Bio::Idle);
    match();
    PianoFpResetRequest reset{};
    PianoFpIrqStatus result{};
    assert(rpc(PianoFpReset, &reset, sizeof(reset), &result, sizeof(result)) == kIOReturnSuccess);
    assert(d.bio_.stage == Bio::Idle);
    match();
    d.sleepWake_ = true;
    d.applyPower(false);
    d.applyPower(true);
    assert(arm() == kIOReturnNotPermitted);
    q.op = 0;
    for (int failure : {1, 2, 3, 4, 0}) {
        send(PianoFpEnrollStart);
        send(PianoFpEnrollStep);
        q.error = 1045;
        irq();
        q.error = 0;
        q.stale = failure == 1;
        q.failed = failure == 2;
        irq();
        q.failed = q.stale = false;
        irq();
        send(PianoFpEnrollFinish);
        allowBind = !failure;
        q.stale = failure == 3;
        const auto status = send(PianoFpDbSave);
        q.stale = false;
        assert(status == (!failure ? PianoFpBindingBound :
                          failure == 3 ? PianoFpBindingNone : PianoFpBindingUnbound));
        assert(d.bio_.stage == Bio::Idle);
    }
    assert(bindings == 2);
    q.op = 1;
    match();
    // Native sleep/wake cancels active native op, wipes receipt, releases ownerKind_, and notifies services.
    {
        AppleBiometricServices svc;
        d.bioServices_ = &svc;
        d.ownerKind_ = PianoFingerprint::OwnerKind::Native;
        d.nativeActive_ = true;
        d.nativeCancelRequested_ = false;
        const uint64_t epochBefore = d.nativeEpoch_;
        d.setPowerState(sm8750power::kOff, nullptr);
        assert(d.bio_.stage == Bio::Idle && d.nativeCancelRequested_ &&
               d.nativeEpoch_ == epochBefore + 1u &&
               d.ownerKind_ == PianoFingerprint::OwnerKind::None && !d.nativeActive_);
        d.nativeCancelRequested_ = false;
        d.bio_.stage = Bio::Matched;
        d.setPowerState(sm8750power::kOn, nullptr);
        assert(d.bio_.stage == Bio::Idle && d.nativeCancelRequested_ &&
               d.nativeEpoch_ == epochBefore + 2u);
        d.bioServices_ = nullptr;
        d.ownerKind_ = PianoFingerprint::OwnerKind::RouteB;
        d.owner_ = &client;
    }
    match();
    d.releaseClient(&client);
    assert(d.bio_.stage == Bio::Idle && arm() == kIOReturnOffline);
}
