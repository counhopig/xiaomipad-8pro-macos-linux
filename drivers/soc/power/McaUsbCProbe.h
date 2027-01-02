// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "McaInput.h"

namespace sm8750power {
using pianopower::McaInput;
// Worker-only diagnostics. The callback hands off a single matching reply
// under the existing inbox lock, outside the queue counted by write guards.
class McaUsbCProbe {
    static constexpr uint32_t props[] = {0x2100c, 0x2100d, 0x2100e, 0x21011};
    struct Sample {
        const char *status;
        uint32_t rc, size, words[3];
    } samples[8] = {};
    unsigned done = 0, retries = 0;
    uint64_t nextOffer = 0, nextStart = 0;
    unsigned attachment = 0;
    uint32_t generation = 0;

    bool refused(int rc) {
        pending = false;
        // Two more idle opportunities per slot, spaced by a worker tick
        // (100 ms during UCSI). Never retry a possible wire timeout.
        if (rc == -1 && retries < 2) {
            ++retries;
            nextOffer = sent + 100;
            return false;
        }
        samples[done++] = {"send", uint32_t(rc), 0, {}};
        invalid = true;
        retries = 0;
        return true;
    }
    uint64_t sent = 0;
    bool pending = false, invalid = false;
    uint32_t offers[7][3] = {};

public:
    enum class Candidate : uint8_t { Unknown, Ambiguous, Os3, Os4 };

    // PianoMca.h documents the insertion at 0x2100b. Only suggest a
    // table for UFP + SNK_Ready at adjacent IDs with corroborating 0x21011.
    // A scalar there is never evidence of authentication.
    Candidate candidate() const {
        if (done != 8 || invalid) return Candidate::Unknown;
        const auto c = samples[0].words[0], d = samples[1].words[0];
        const auto e = samples[2].words[0], f = samples[3].words[0];
        if (c > 2 || d > 2 || e > 2) return Candidate::Unknown;
        unsigned n = 7;
        while (n && !offers[n-1][0] && !offers[n-1][1] && !offers[n-1][2]) --n;
        uint32_t out[7];
        if (c == 1 && d == 2 && e <= 1 && pianopower::piano_contract_firmware_pdos(offers,n,out))
            return Candidate::Os3;
        if (d == 1 && e == 2 && f <= 1 && n <= 1 && !offers[0][1] && !offers[0][2])
            return Candidate::Os4;
        return Candidate::Ambiguous;
    }

    // Only a clean, consistent two-round reply can contradict OS4.
    // Transient send/timeout/mismatch errors never revoke an identified boot.
    // 0x2100e=3 was observed on real OS4 silicon and is not a contradiction.
    bool contradictsOs4() const {
        if (done != 8 || invalid) return false;
        unsigned n = 7;
        while (n && !offers[n-1][0] && !offers[n-1][1] && !offers[n-1][2]) --n;
        return candidate() == Candidate::Os3 || offers[0][0] > 1 || n > 1 || offers[0][1] || offers[0][2];
    }

private:
    const char *classification() const {
        switch (candidate()) {
            case Candidate::Os3: return "os3-candidate";
            case Candidate::Os4: return "os4-candidate";
            case Candidate::Ambiguous: return "ambiguous";
            default: return "unknown";
        }
    }

public:
    // Independent of diagnostic collection. A missing tag is never proof
    // of ownership. Only a queued normal GET can admit one shared reply.
    struct NormalGet {
        uint32_t epoch, pd, prop, id;
        uint64_t sent;

        static bool shared(uint32_t key) { return key == props[2] || key == props[3]; }
        bool admit(uint32_t link, uint32_t service, const uint8_t *p, unsigned n, uint64_t now) {
            if (!shared(pbat_le32(p+12))) return true;
            if (n != 280 || !id || epoch != link || pd != service || prop != pbat_le32(p+12) ||
                id != pbat_le32(p+20) || now - sent >= McaInput::kTimeoutMs) return false;
            *this = {};
            return true;
        }
    };

    struct Reply {
        uint32_t epoch, pd, id, prop, size;
        uint64_t at, deadline;
        bool duplicate, waking, busy;
        uint8_t bytes[280];

        void wake() {
            *this = {};
            waking = true;
        }
        void arm(uint32_t link, uint32_t service, const uint8_t *request, uint64_t started) {
            epoch = link;
            pd = service;
            prop = pbat_le32(request+12);
            id = pbat_le32(request+16);
            deadline = started + McaInput::kTimeoutMs;
            // Reuse the reply buffer until the DSP takes the request.
            for (unsigned i = 0; i < 276; ++i) bytes[i] = request[i];
        }
        bool fill(uint32_t link, uint32_t service, uint32_t token, uint8_t *out, unsigned n, uint64_t now) {
            if (!prop || epoch != link || pd != service || id != token || size || n != 276 || now >= deadline)
                return false;
            for (unsigned i = 0; i < n; ++i) out[i] = bytes[i];
            deadline = 0;
            return true;
        }

        // Only a live match wakes the worker. Drop all other tagged
        // replies, including those from before a same-link wake.
        enum Route { Inbox, Drop, Captured };
        Route route(NormalGet &normal, uint32_t link, uint32_t service, const uint8_t *p, unsigned n, uint64_t now) {
            if (n < 24 || pbat_le32(p) != PBM_OWNER || pbat_le32(p+4) != PBM_TYPE_REQUEST ||
                pbat_le32(p+8) != 1) return Inbox;
            if (!(pbat_le32(p+20) & McaInput::probeBit))
                return normal.admit(link,service,p,n,now) ? Inbox : Drop;
            return capture(link,service,p,n,now) ? Captured : Drop;
        }

        bool capture(uint32_t link, uint32_t service, const uint8_t *p, unsigned n, uint64_t now) {
            if (busy || !prop || epoch != link || pd != service || n < 24 || pbat_le32(p) != PBM_OWNER ||
                pbat_le32(p+4) != PBM_TYPE_REQUEST || pbat_le32(p+8) != 1 ||
                pbat_le32(p+12) != prop || pbat_le32(p+20) != id) return false;
            if (!size) {
                duplicate = false;
                size = n;
                at = now;
                for (unsigned i = 0; i < n && i < sizeof bytes; ++i) bytes[i] = p[i];
            } else duplicate = true;
            return true;
        }
    };

    static bool digest(const uint8_t *data, char (&out)[65]) {
        if (!data) return false;
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < 32; ++i) {
            out[2*i] = hex[data[i] >> 4];
            out[2*i+1] = hex[data[i] & 15];
        }
        out[64] = 0;
        return true;
    }

    template<class Service, class Format>
    void publish(Service *service, Format format) const {
        char text[640];
        summary(text,format);
        service->setProperty("McaUsbCProbe",text);
    }

    template<class Service, class Format>
    void reset(Service *service, bool ready, const uint8_t *data, Format format) {
        *this = {};
        char hex[65];
        if (ready && digest(data,hex)) service->setProperty("AdspMetadataSha256",hex);
        else service->removeProperty("AdspMetadataSha256");
        if (ready) publish(service,format);
        else service->removeProperty("McaUsbCProbe");
    }

    bool resume(Reply &r) {
        if (!r.waking) return false;
        r = {};
        *this = {};
        return true;
    }

    // Track the published snapshot. Pending notifications and age suspend
    // write authorization without changing the attachment. Retire under the inbox
    // lock, even while control owns the bus. Wait one quiet second and
    // space starts by at least one full eight-slot timeout window.
    bool observe(Reply &r, const Sm8750ChargeContract &c, uint64_t now) {
        const unsigned state = !c.status_valid ? 1 :
            2u | (c.connected ? 4u : 0u) | (c.connected && c.sink ? 8u : 0u) |
            (c.valid ? 16u : 0u) | (sm8750_contract_power_mode(&c) << 5);
        if (!attachment || (attachment == state && generation == c.generation)) {
            generation = c.generation;
            attachment = state;
            return false;
        }
        const auto limit = nextStart;
        r = {};
        *this = {};
        attachment = state;
        generation = c.generation;
        nextStart = limit;
        nextOffer = now + McaInput::kTimeoutMs;
        if (nextOffer < limit) nextOffer = limit;
        return true;
    }

    bool complete() const { return done == 8; }

    // True when a send error completed a slot immediately.
    template<class Send>
    bool poll(McaInput &in, uint64_t now, Send send) {
        if (now < nextOffer || complete() || pending || in.pending || in.source.busy() || in.field != McaInput::Count) return false;
        if (!done && !retries) nextStart = now + 8*McaInput::kTimeoutMs;
        sent = now;
        pending = true;
        int rc = 0;
        if (!in.read(props[done%4], [&](const uint8_t *p, unsigned n) {
            rc = send(p,n);
            return rc;
        },true)) return refused(rc);
        return false;
    }

    // Called under the inbox lock. Match the entire fixed GET payload,
    // including all seven possible OS3 PDO tuples, across both rounds.
    bool collect(Reply &r, uint64_t now) {
        if (pending && r.busy) {
            r = {};
            return refused(-1);
        }
        if (!pending || (!r.size && now - sent < McaInput::kTimeoutMs)) return false;
        Sample &s = samples[done];
        s.size = r.size;
        if (r.size) s.rc = pbat_le32(r.bytes+16);
        const bool expired = !r.size || r.at - sent >= McaInput::kTimeoutMs;
        s.status = expired ? "timeout" :
                   r.size != sizeof r.bytes ? "length" : s.rc ? "error" : "ok";
        if (r.duplicate && r.size) s.status = "duplicate";
        if (expired || r.size != sizeof r.bytes || s.rc || r.duplicate) invalid = true;
        for (unsigned i = 0; i < 64 && 28+4*i <= r.size; ++i) {
            uint32_t v = pbat_le32(r.bytes+24+4*i);
            if (i < 3) s.words[i] = v;
            if (done%4 == 3 && i < 21) {
                auto &word = offers[i/3][i%3];
                if (done < 4) word = v;
                else if (word != v) invalid = true;
            } else if (i ? v != 0 : done >= 4 && samples[done-4].words[0] != v) invalid = true;
        }
        retries = 0;
        ++done;
        pending = false;
        r = {};
        return true;
    }

    template<class Format>
    void summary(char (&out)[640], Format format) const {
        int used = format(out,sizeof out,"rounds=%u class=%s",done/4,classification());
        for (unsigned i = 0; i < done && used > 0 && unsigned(used) < sizeof out; ++i) {
            const auto &s = samples[i];
            used += format(out+used,sizeof out-used," r%u.%x=%s/%x/%u/%x,%x,%x",
                           1+i/4,props[i%4],s.status,s.rc,s.size,s.words[0],s.words[1],s.words[2]);
        }
    }
};

// Boot-session MCA USB-C property-table selector. Known digests use the
// allowlist immediately. Unlisted firmware stays fail-closed until two
// consistent, error-free os4-candidate rounds complete on a fresh connected
// PD sink. Only OS4 property IDs are implemented, so os3-candidate never
// promotes. Any clean contradictory round revokes and locks out promotion.
class McaProfile {
public:
    enum class Source : uint8_t { None, Allowlist, ProbeOs4 };
    enum class Event : uint8_t { None, PromotedOs4, Contradicted };

private:
    uint8_t digest_[32] = {};
    bool hasDigest_ = false, disqualified_ = false;
    uint8_t source_ = uint8_t(Source::None);

    static bool sameDigest(const uint8_t *a, const uint8_t *b) {
        for (unsigned i = 0; i < 32; ++i)
            if (a[i] != b[i]) return false;
        return true;
    }
    void setSource(Source s) {
        __atomic_store_n(&source_, uint8_t(s), __ATOMIC_RELEASE);
    }

public:
    Source source() const {
        return static_cast<Source>(__atomic_load_n(&source_, __ATOMIC_ACQUIRE));
    }
    bool isOs4() const {
        const Source s = source();
        return s == Source::Allowlist || s == Source::ProbeOs4;
    }
    const char *sourceName() const {
        switch (source()) {
            case Source::Allowlist: return "allowlist";
            case Source::ProbeOs4: return "probe-os4";
            default: return "none";
        }
    }
    static bool isFreshPdSink(const Sm8750ChargeContract &c, uint64_t now) {
        return c.linked && c.status_valid && c.connected && c.sink && c.pd &&
               !c.connector_event && !c.quarantined && !c.notify_pending &&
               sm8750_contract_status_fresh(&c, now);
    }

    // Worker-only under runtime.lock.
    Event observeDigest(const uint8_t *digest) {
        if (!digest) {
            const bool hadProbe = source() == Source::ProbeOs4;
            hasDigest_ = disqualified_ = false;
            for (unsigned i = 0; i < 32; ++i) digest_[i] = 0;
            setSource(Source::None);
            return hadProbe ? Event::Contradicted : Event::None;
        }
        if (pianopower::pianoMcaOs4(digest)) {
            for (unsigned i = 0; i < 32; ++i) digest_[i] = digest[i];
            hasDigest_ = true;
            disqualified_ = false;
            setSource(Source::Allowlist);
            return Event::None;
        }
        if (!hasDigest_ || !sameDigest(digest_, digest)) {
            const bool hadProbe = source() == Source::ProbeOs4;
            for (unsigned i = 0; i < 32; ++i) digest_[i] = digest[i];
            hasDigest_ = true;
            disqualified_ = false;
            setSource(Source::None);
            return hadProbe ? Event::Contradicted : Event::None;
        }
        return Event::None;
    }

    // Worker-only under runtime.lock.
    Event observeProbe(const uint8_t *digest, const McaUsbCProbe &probe,
                       const Sm8750ChargeContract &c, uint64_t now, bool allowPromote = true) {
        const bool digestChanged = !digest || !hasDigest_ || !sameDigest(digest_, digest);
        const Event ev = observeDigest(digest);
        if (digestChanged || ev != Event::None) return ev;
        const Source cur = source();
        if (cur == Source::Allowlist) return Event::None;
        if (probe.contradictsOs4()) {
            disqualified_ = true;
            if (cur == Source::ProbeOs4) {
                setSource(Source::None);
                return Event::Contradicted;
            }
            return Event::None;
        }
        if (cur == Source::None && allowPromote && !disqualified_ &&
            probe.candidate() == McaUsbCProbe::Candidate::Os4 && isFreshPdSink(c, now)) {
            setSource(Source::ProbeOs4);
            return Event::PromotedOs4;
        }
        return Event::None;
    }
};
}
