// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NativeAdrenoTunnel.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

static unsigned gChecks = 0;

static void check(bool ok, const char *expr, int line)
{
    ++gChecks;
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        std::exit(1);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

int main()
{
    // Non-tunnel / short / null / scalar / OOL-input calls stay direct.
    CHECK(nativeAdrenoDecodeTunnel(nullptr, 8, 0, 0, 0, false, false).kind == NativeAdrenoTunnelNone);
    uint8_t shortBuf[7] = {0x4C, 0x4E, 0x54, 0x4E, 0xFF, 0xFF, 0xFF};
    CHECK(nativeAdrenoDecodeTunnel(shortBuf, 4, 0, 0, 0, false, false).kind == NativeAdrenoTunnelNone);
    CHECK(nativeAdrenoDecodeTunnel(shortBuf, 7, 0, 0, 0, false, false).kind == NativeAdrenoTunnelNone);
    uint32_t plain[2] = {1u, 0u};
    CHECK(nativeAdrenoDecodeTunnel(plain, sizeof plain, 0, 0, 0, false, false).kind == NativeAdrenoTunnelNone);

    // Direct V1 64-bit counter/handle whose low 32 bits == 'NTNL' and high 32 bits == 0 (e.g. WaitFence).
    uint32_t zeroMethod[2] = {NativeAdrenoTunnelMagic, 0u};
    CHECK(nativeAdrenoDecodeTunnel(zeroMethod, sizeof zeroMethod, 0, 0, 0, false, false).kind ==
          NativeAdrenoTunnelNone);

    // Valid selector discovery probe: {NTNL, 0xFFFFFFFF}, 8-byte in, 0-byte out, no OOL.
    uint32_t probe[2] = {NativeAdrenoTunnelMagic, NativeAdrenoTunnelProbeMethod};
    const NativeAdrenoTunnelRequest pr = nativeAdrenoDecodeTunnel(probe, sizeof probe, 0, 0, 0, false, false);
    CHECK(pr.kind == NativeAdrenoTunnelProbe);
    CHECK(pr.method == NativeAdrenoTunnelProbeMethod);
    CHECK(pr.payload == nullptr && pr.payload_size == 0);

    // Scalar inputs/outputs and OOL inputs bypass tunnel decoding.
    CHECK(nativeAdrenoDecodeTunnel(probe, sizeof probe, 0, 1, 0, false, false).kind == NativeAdrenoTunnelNone);
    CHECK(nativeAdrenoDecodeTunnel(probe, sizeof probe, 0, 0, 1, false, false).kind == NativeAdrenoTunnelNone);
    CHECK(nativeAdrenoDecodeTunnel(probe, sizeof probe, 0, 0, 0, true, false).kind == NativeAdrenoTunnelNone);

    // Malformed probes (non-zero output, OOL output, or trailing bytes) are rejected.
    CHECK(nativeAdrenoDecodeTunnel(probe, sizeof probe, 16, 0, 0, false, false).kind == NativeAdrenoTunnelMalformed);
    CHECK(nativeAdrenoDecodeTunnel(probe, sizeof probe, 0, 0, 0, false, true).kind == NativeAdrenoTunnelMalformed);
    uint32_t longProbe[3] = {NativeAdrenoTunnelMagic, NativeAdrenoTunnelProbeMethod, 0u};
    CHECK(nativeAdrenoDecodeTunnel(longProbe, sizeof longProbe, 0, 0, 0, false, false).kind ==
          NativeAdrenoTunnelMalformed);

    // Zero-payload tunneled call (e.g. Query = 1, GetDeviceInfo = 15, GetStatus = 8).
    uint32_t queryHdr[2] = {NativeAdrenoTunnelMagic, 1u};
    const NativeAdrenoTunnelRequest qr = nativeAdrenoDecodeTunnel(queryHdr, sizeof queryHdr, 16, 0, 0, false, false);
    CHECK(qr.kind == NativeAdrenoTunnelCall);
    CHECK(qr.method == 1u);
    CHECK(qr.payload == nullptr && qr.payload_size == 0);

    // Zero-output tunneled call with OOL output descriptor must be rejected as malformed.
    uint32_t freeHdr[4] = {NativeAdrenoTunnelMagic, 4u, 7u, 0u};
    CHECK(nativeAdrenoDecodeTunnel(freeHdr, sizeof freeHdr, 0, 0, 0, false, true).kind ==
          NativeAdrenoTunnelMalformed);

    // Payload-bearing tunneled call (e.g. CreateQueue = 11 with 8-byte payload).
    uint8_t msg[16] = {};
    uint32_t hdr[2] = {NativeAdrenoTunnelMagic, 11u};
    uint64_t body = 0x123456789ABCDEF0ull;
    std::memcpy(msg, hdr, sizeof hdr);
    std::memcpy(msg + 8, &body, sizeof body);
    const NativeAdrenoTunnelRequest cr = nativeAdrenoDecodeTunnel(msg, sizeof msg, 8, 0, 0, false, false);
    CHECK(cr.kind == NativeAdrenoTunnelCall);
    CHECK(cr.method == 11u);
    CHECK(cr.payload == msg + 8 && cr.payload_size == 8);
    uint64_t decoded = 0;
    std::memcpy(&decoded, cr.payload, sizeof decoded);
    CHECK(decoded == body);

    // Unaligned input buffer safety under UBSan.
    uint8_t unaligned[17] = {};
    std::memcpy(unaligned + 1, msg, sizeof msg);
    const NativeAdrenoTunnelRequest ur =
        nativeAdrenoDecodeTunnel(unaligned + 1, sizeof msg, 8, 0, 0, false, false);
    CHECK(ur.kind == NativeAdrenoTunnelCall);
    CHECK(ur.method == 11u);
    CHECK(ur.payload == unaligned + 9 && ur.payload_size == 8);

    // Full NativeAdrenoAbiSubmit payload boundary (8 + 3104 = 3112 bytes).
    uint8_t submitBuf[8 + 3104] = {};
    uint32_t submitHdr[2] = {NativeAdrenoTunnelMagic, 5u};
    std::memcpy(submitBuf, submitHdr, sizeof submitHdr);
    const NativeAdrenoTunnelRequest sr =
        nativeAdrenoDecodeTunnel(submitBuf, sizeof submitBuf, 16, 0, 0, false, false);
    CHECK(sr.kind == NativeAdrenoTunnelCall);
    CHECK(sr.method == 5u);
    CHECK(sr.payload == submitBuf + 8 && sr.payload_size == 3104u);

    std::printf("PASS: %u native-adreno-tunnel checks\n", gChecks);
    return 0;
}
