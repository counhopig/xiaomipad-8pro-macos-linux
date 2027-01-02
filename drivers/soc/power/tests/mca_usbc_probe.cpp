// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "McaUsbCProbe.h"

using namespace pianopower;
using sm8750power::McaProfile;
using sm8750power::McaUsbCProbe;

struct Link {
    McaUsbCProbe probe;
    McaUsbCProbe::Reply r{};
    McaInput in;
    unsigned gets = 0, serial = 0;
    uint64_t now = 10;
    uint8_t frame[281]{};
    char text[640]{};

    char digestText[65]{};
    void setProperty(const char *key, const char *value) {
        if (!strcmp(key,"AdspMetadataSha256")) snprintf(digestText,sizeof digestText,"%s",value);
        else {
            assert(!strcmp(key,"McaUsbCProbe"));
            snprintf(text,sizeof text,"%s",value);
        }
    }
    void removeProperty(const char *key) { setProperty(key,""); }

    void issue(int rc = 0) {
        const unsigned before = gets;
        assert(probe.poll(in,now,[&](const uint8_t *p, unsigned n) {
            constexpr unsigned ids[] = {0x2100c,0x2100d,0x2100e,0x21011};
            assert(n == 276 && pbat_le32(p) == PBM_OWNER && pbat_le32(p+4) == PBM_TYPE_REQUEST);
            assert(pbat_le32(p+8) == 1 && pbat_le32(p+12) == ids[gets%4]);
            for (unsigned i = 20; i < n; ++i) assert(!p[i]);
            ++gets;
            r.prop = pbat_le32(p+12);
            r.id = pbat_le32(p+16);
            assert(r.id == ((3u << 30) | ++serial));
            memset(frame,0,sizeof frame);
            memcpy(frame,p,16);
            pbat_put32(frame+20,r.id);
            return rc;
        }) == (rc != 0));
        assert(gets == before+1);
        if (rc) r = {};
    }
    void blocked() {
        assert(!probe.poll(in,now,[](const uint8_t *, unsigned) { assert(false); return 1; }));
    }
    enum Fault { None, Mismatch, Short, Long, Error, Timeout, Late, Send, Tail, Duplicate, Padding };
    void run(bool os3, Fault fault = None, bool empty = false) {
        for (unsigned i = 0; i < 8; ++i) {
            const Fault f = i == 7 ? fault : None;
            issue(f == Send ? -5 : 0);
            if (f == Send) continue;
            blocked();
            assert(!probe.collect(r,now+999));
            if (f == Timeout) {
                now += 1000;
                assert(probe.collect(r,now));
                continue;
            }
            constexpr unsigned old[] = {1,2,0,5000}, current[] = {0,1,2,0};
            const unsigned idx = i % 4;
            const unsigned v = empty ? 0u : (os3 ? old[idx] : current[idx]);
            pbat_put32(frame+24,f == Mismatch ? 1 : v);
            if (os3 && idx == 3) {
                pbat_put32(frame+28,5000);
                pbat_put32(frame+32,3000);
                pbat_put32(frame+36,9000);
                pbat_put32(frame+40,9000);
                pbat_put32(frame+44,f == Tail ? 2000 : 3000);
            }
            if (f == Padding) frame[279] = 1;
            if (f == Error) pbat_put32(frame+16,17);
            assert(!r.capture(1,0,frame,280,now) && !r.capture(0,1,frame,280,now));
            for (unsigned j = 0; j < 24; j += 4) {
                if (j == 16) continue;
                frame[j] ^= 1;
                assert(!r.capture(0,0,frame,280,now));
                frame[j] ^= 1;
            }
            assert(!r.capture(0,0,frame,23,now));
            now += f == Late ? 1000 : 1;
            assert(r.capture(0,0,frame,f == Short ? 27 : f == Long ? 281 : 280,now));
            if (f == Duplicate) assert(r.capture(0,0,frame,280,now));
            assert(probe.collect(r,now));
            assert(!r.capture(0,0,frame,280,now));
            probe.publish(this,snprintf);
            if (i < 7) assert(strstr(text,"class=unknown"));
        }
        blocked();
        probe.publish(this,snprintf);
        assert(probe.complete() && strstr(text,"rounds=2"));
        assert(strstr(text,fault != None ? "class=unknown" : empty ? "class=ambiguous" :
                           os3 ? "class=os3-candidate" : "class=os4-candidate"));
    }
};

int main() {
    uint8_t digest[32] = {0x01,0xab,0xff};
    char hex[65];
    assert(!pianoMcaOs4(digest) && !McaUsbCProbe::digest(nullptr,hex));
    assert(McaUsbCProbe::digest(digest,hex));
    assert(!strcmp(hex,"01abff0000000000000000000000000000000000000000000000000000000000"));
    Link link;
    link.probe.reset(&link,true,digest,snprintf);
    assert(!strcmp(hex,link.digestText));
    link.run(false);
    assert(link.gets == 8 && !pianoMcaOs4(digest));
    assert(strstr(link.text,"r1.2100c=ok/0/280/0,0,0 r1.2100d=ok/0/280/1,0,0"));
    assert(strstr(link.text,"r2.2100e=ok/0/280/2,0,0 r2.21011=ok/0/280/0,0,0"));
    link.probe.reset(&link,false,nullptr,snprintf);
    assert(!*link.text && !*link.digestText);
    link.probe.reset(&link,true,digest,snprintf);
    link.issue();
    link.r = {};
    link.probe.reset(&link,true,nullptr,snprintf);
    assert(!*link.digestText && !strcmp(link.text,"rounds=0 class=unknown"));
    assert(!link.r.capture(0,0,link.frame,280,link.now));
    link.gets = 0; // Restart at 0x2100c, retaining the wire serial.
    link.run(true);
    assert(strstr(link.text,"r2.21011=ok/0/280/1388,1388,bb8"));
    Link{}.run(false,Link::None,true);
    for (int f = Link::Mismatch; f <= Link::Padding; ++f) {
        Link bad;
        bad.run(f == Link::Tail,Link::Fault(f));
        if (f == Link::Short) assert(strstr(bad.text,"length/0/27"));
        if (f == Link::Error) assert(strstr(bad.text,"error/11/280"));
        if (f == Link::Timeout) assert(strstr(bad.text,"timeout/0/0"));
        if (f == Link::Send) assert(strstr(bad.text,"send/fffffffb/0"));
    }
    // A permanently occupied reliable queue costs exactly three offers
    // per slot. No worker spin and no reuse of a rejected serial.
    Link denied;
    unsigned attempts = 0;
    for (unsigned slot = 0; slot < 8; ++slot) {
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            assert(denied.probe.poll(denied.in,denied.now,[&](const uint8_t *p, unsigned) {
                assert(pbat_le32(p+16) == (0xc0000000u | ++attempts));
                if (!slot) assert(pbat_le32(p+12) == 0x2100c);
                return -1;
            }) == (attempt == 2));
            denied.now += 99;
            if (attempt != 2) denied.blocked();
            ++denied.now;
        }
    }
    denied.blocked();
    denied.probe.publish(&denied,snprintf);
    assert(attempts == 24 && denied.probe.complete());
    assert(strstr(denied.text,"rounds=2 class=unknown r1.2100c=send/ffffffff/0/0,0,0"));
    assert(strstr(denied.text,"r2.21011=send/ffffffff/0/0,0,0"));

    // A pending diagnostic cannot hold up a telemetry train. Its next
    // slot must wait while the telemetry reply is outstanding.
    Link busy;
    busy.issue();
    Sm8750ChargeContract c{};
    c.linked = c.connected = c.sink = c.status_valid = c.seq = 1;
    unsigned reads = 0;
    busy.in.poll(c,busy.now,0,[&](const uint8_t *p, unsigned n) {
        assert(n == 276 && pbat_le32(p+8) == 1 && pbat_le32(p+12) == 0x20002);
        assert(pbat_le32(p+16) == busy.serial+1);
        ++reads;
        return 0;
    });
    assert(reads == 1 && busy.r.capture(0,0,busy.frame,280,busy.now));
    assert(busy.probe.collect(busy.r,busy.now));
    busy.blocked();

    // Dynamic MCA profile selection.
    const uint8_t knownFw[][32] = {PIANO_MCA_OS4_METADATA};
    // Global OS4.0.1.0.XPYMIXM combined PAS metadata SHA-256 (not allowlisted).
    const uint8_t globalOs4[32] = {
        0xfa,0xe1,0xae,0x0d,0x68,0x09,0x1f,0xc3,0x6a,0x43,0xc7,0xc0,0xa3,0xcc,0xe9,0x2e,
        0x8d,0xfc,0xd2,0x9e,0x0f,0xa9,0x36,0x63,0x94,0x08,0xa3,0x37,0x44,0xed,0x08,0xd8
    };
    assert(!pianoMcaOs4(globalOs4));
    auto makePdContract = [](uint64_t now, bool connected = true, bool pd = true) {
        Sm8750ChargeContract k{};
        k.linked = k.initialized = k.status_valid = 1;
        k.connected = connected;
        k.sink = connected;
        k.pd = connected && pd;
        k.rdo = k.pd ? 319074604u : 0u; // 0x1304b12c (5 V / 3 A fixed)
        k.last_error = k.pd ? SM8750_CONTRACT_RDO : SM8750_CONTRACT_OK;
        k.generation = 1;
        k.updated_ms = now;
        return k;
    };
    auto feedTwoRounds = [](Link &l, const uint32_t w0[4], uint32_t p1 = 0, uint32_t p2 = 0,
                            uint32_t p3 = 0, uint32_t p4 = 0, uint32_t p5 = 0,
                            Link::Fault fault = Link::None, unsigned stopAfter = 8) {
        l.probe.reset(&l,true,nullptr,snprintf);
        for (unsigned i = 0; i < stopAfter; ++i) {
            const Link::Fault f = i == stopAfter - 1 ? fault : Link::None;
            l.issue(f == Link::Send ? -5 : 0);
            if (f == Link::Send) continue;
            if (f == Link::Timeout) {
                l.now += 1000;
                assert(l.probe.collect(l.r,l.now));
                continue;
            }
            const unsigned idx = i % 4;
            pbat_put32(l.frame+24,(f == Link::Mismatch && i >= 4) ? w0[idx] ^ 1u : w0[idx]);
            if (idx == 3) {
                pbat_put32(l.frame+28,p1);
                pbat_put32(l.frame+32,p2);
                pbat_put32(l.frame+36,p3);
                pbat_put32(l.frame+40,p4);
                pbat_put32(l.frame+44,f == Link::Tail ? 2000u : p5);
            }
            if (f == Link::Error) pbat_put32(l.frame+16,17);
            if (f == Link::Padding) l.frame[279] = 1;
            l.now += f == Link::Late ? 1000 : 1;
            assert(l.r.capture(0,0,l.frame,f == Link::Short ? 27 : f == Link::Long ? 281 : 280,l.now));
            if (f == Link::Duplicate) assert(l.r.capture(0,0,l.frame,280,l.now));
            assert(l.probe.collect(l.r,l.now));
        }
    };

    // Allowlisted CN firmware takes the fast path and ignores ambiguous/os3/unknown probes.
    for (const auto &fw : knownFw) {
        McaProfile profile;
        assert(profile.observeDigest(fw) == McaProfile::Event::None);
        assert(profile.source() == McaProfile::Source::Allowlist && profile.isOs4());
        assert(!strcmp(profile.sourceName(),"allowlist"));
        Link cn;
        const uint32_t os3Words[4] = {1,2,0,5000};
        feedTwoRounds(cn,os3Words,5000,3000,9000,9000,3000);
        assert(cn.probe.candidate() == McaUsbCProbe::Candidate::Os3);
        assert(cn.probe.contradictsOs4());
        assert(profile.observeProbe(fw,cn.probe,makePdContract(cn.now),cn.now) == McaProfile::Event::None);
        assert(profile.source() == McaProfile::Source::Allowlist && profile.isOs4());
    }

    // Unknown Global OS4.0.1.0 unplugged stays fail-closed (idle/firmware, Supervised=0).
    {
        McaProfile profile;
        assert(profile.observeDigest(globalOs4) == McaProfile::Event::None);
        assert(profile.source() == McaProfile::Source::None && !profile.isOs4());
        assert(!strcmp(profile.sourceName(),"none"));
        Link unplugged;
        const uint32_t unpl[4] = {0,0,1,0};
        feedTwoRounds(unplugged,unpl);
        assert(unplugged.probe.candidate() == McaUsbCProbe::Candidate::Ambiguous);
        assert(!unplugged.probe.contradictsOs4());
        assert(profile.observeProbe(globalOs4,unplugged.probe,makePdContract(unplugged.now,false),unplugged.now)
               == McaProfile::Event::None);
        assert(profile.source() == McaProfile::Source::None && !profile.isOs4());

        // Single round or errored/conflicting two-round probes stay fail-closed.
        const uint32_t os4Words[4] = {0,1,2,0};
        for (unsigned stopAfter : {1u, 4u, 7u}) {
            Link partial;
            feedTwoRounds(partial,os4Words,0,0,0,0,0,Link::None,stopAfter);
            assert(partial.probe.candidate() == McaUsbCProbe::Candidate::Unknown);
            assert(!partial.probe.contradictsOs4());
            assert(profile.observeProbe(globalOs4,partial.probe,makePdContract(partial.now),partial.now)
                   == McaProfile::Event::None);
            assert(!profile.isOs4());
        }
        for (int f = Link::Mismatch; f <= Link::Padding; ++f) {
            Link bad;
            feedTwoRounds(bad,os4Words,0,0,0,0,0,Link::Fault(f));
            assert(bad.probe.candidate() == McaUsbCProbe::Candidate::Unknown);
            assert(!bad.probe.contradictsOs4());
            assert(profile.observeProbe(globalOs4,bad.probe,makePdContract(bad.now),bad.now)
                   == McaProfile::Event::None);
            assert(!profile.isOs4());
        }

        // Plugged Global OS4.0.1.0 with non-fresh / non-PD / inbox-busy states must wait.
        Link plugged;
        feedTwoRounds(plugged,os4Words);
        assert(plugged.probe.candidate() == McaUsbCProbe::Candidate::Os4);
        assert(!plugged.probe.contradictsOs4());
        for (int veto = 0; veto < 9; ++veto) {
            auto k = makePdContract(plugged.now);
            bool allowPromote = true;
            if (veto == 0) k.connected = 0;
            if (veto == 1) k.sink = 0;
            if (veto == 2) k.pd = 0;
            if (veto == 3) k.status_valid = 0;
            if (veto == 4) k.notify_pending = 1;
            if (veto == 5) k.connector_event = 1;
            if (veto == 6) k.quarantined = 1;
            if (veto == 7) k.updated_ms = plugged.now - SM8750_CONTRACT_FRESH_MS - 1;
            if (veto == 8) allowPromote = false;
            assert(profile.observeProbe(globalOs4,plugged.probe,k,plugged.now,allowPromote)
                   == McaProfile::Event::None);
            assert(!profile.isOs4());
        }
        // First clean admission on fresh connected PD sink promotes to probe-os4.
        auto freshPd = makePdContract(plugged.now);
        assert(freshPd.rdo == 0x1304b12cu && freshPd.last_error == SM8750_CONTRACT_RDO);
        assert(profile.observeProbe(globalOs4,plugged.probe,freshPd,plugged.now)
               == McaProfile::Event::PromotedOs4);
        assert(profile.source() == McaProfile::Source::ProbeOs4 && profile.isOs4());
        assert(!strcmp(profile.sourceName(),"probe-os4"));

        // Unplug, non-PD idle, 0x2100e=3 (real CN OS4 RC3), and transient errors keep probe-os4.
        Link afterUnplug;
        feedTwoRounds(afterUnplug,unpl);
        assert(profile.observeProbe(globalOs4,afterUnplug.probe,makePdContract(afterUnplug.now,false),afterUnplug.now)
               == McaProfile::Event::None);
        assert(profile.isOs4());
        const uint32_t idle5v[4] = {0,1,1,0};
        feedTwoRounds(afterUnplug,idle5v);
        assert(profile.observeProbe(globalOs4,afterUnplug.probe,makePdContract(afterUnplug.now,true,false),afterUnplug.now)
               == McaProfile::Event::None);
        assert(profile.isOs4());
        const uint32_t state3[4] = {0,1,3,0};
        feedTwoRounds(afterUnplug,state3);
        assert(!afterUnplug.probe.contradictsOs4());
        assert(profile.observeProbe(globalOs4,afterUnplug.probe,makePdContract(afterUnplug.now),afterUnplug.now)
               == McaProfile::Event::None);
        assert(profile.isOs4());
        feedTwoRounds(afterUnplug,os4Words,0,0,0,0,0,Link::Timeout);
        assert(profile.observeProbe(globalOs4,afterUnplug.probe,makePdContract(afterUnplug.now),afterUnplug.now)
               == McaProfile::Event::None);
        assert(profile.isOs4());
    }

    // Hard contradictions revoke probe-os4 and lock out re-promotion (also os3-candidate never promotes).
    for (int kind = 0; kind < 4; ++kind) {
        McaProfile profile;
        assert(profile.observeDigest(globalOs4) == McaProfile::Event::None);
        Link ok;
        const uint32_t os4Words[4] = {0,1,2,0};
        feedTwoRounds(ok,os4Words);
        if (kind != 0) {
            assert(profile.observeProbe(globalOs4,ok.probe,makePdContract(ok.now),ok.now)
                   == McaProfile::Event::PromotedOs4);
            assert(profile.isOs4());
        }
        Link bad;
        if (kind <= 1) {
            const uint32_t os3Words[4] = {1,2,0,5000};
            feedTwoRounds(bad,os3Words,5000,3000,9000,9000,3000);
        } else if (kind == 2) {
            const uint32_t pdoLeak[4] = {0,0,0,5000};
            feedTwoRounds(bad,pdoLeak,5000,3000);
        } else if (kind == 3) {
            const uint32_t badScalar[4] = {0,1,2,2};
            feedTwoRounds(bad,badScalar);
        }
        assert(bad.probe.contradictsOs4());
        const auto ev = profile.observeProbe(globalOs4,bad.probe,makePdContract(bad.now),bad.now);
        assert(ev == (kind == 0 ? McaProfile::Event::None : McaProfile::Event::Contradicted));
        assert(profile.source() == McaProfile::Source::None && !profile.isOs4());
        // Disqualified digest never re-promotes even on a subsequent clean os4-candidate.
        assert(profile.observeProbe(globalOs4,ok.probe,makePdContract(ok.now),ok.now)
               == McaProfile::Event::None);
        assert(!profile.isOs4());
    }

    // Digest change revokes without carrying over a previous digest's probe result.
    {
        McaProfile profile;
        Link ok;
        const uint32_t os4Words[4] = {0,1,2,0};
        feedTwoRounds(ok,os4Words);
        uint8_t otherUnknown[32] = {0xaa,0xbb,0xcc};
        assert(profile.observeDigest(globalOs4) == McaProfile::Event::None);
        assert(profile.observeProbe(otherUnknown,ok.probe,makePdContract(ok.now),ok.now)
               == McaProfile::Event::None);
        assert(!profile.isOs4());
        assert(profile.observeProbe(otherUnknown,ok.probe,makePdContract(ok.now),ok.now)
               == McaProfile::Event::PromotedOs4);
        assert(profile.observeProbe(globalOs4,ok.probe,makePdContract(ok.now),ok.now)
               == McaProfile::Event::Contradicted);
        assert(!profile.isOs4());
        assert(profile.observeProbe(globalOs4,ok.probe,makePdContract(ok.now),ok.now)
               == McaProfile::Event::PromotedOs4);
        assert(profile.observeDigest(nullptr) == McaProfile::Event::Contradicted);
        assert(!profile.isOs4());
    }

    puts("PASS MCA USB-C probe");
}
