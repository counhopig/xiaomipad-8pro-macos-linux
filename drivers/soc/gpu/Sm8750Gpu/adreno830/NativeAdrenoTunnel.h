/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* 'NTNL' IOKit struct-method tunnel decoder for AGXDeviceUserClient::externalMethod.
 * Allows sandboxed Metal plugins (such as NativeAdrenoMetalV2) to probe any
 * sandbox-admitted selector 0..255 with {0x4E544E4C, 0xFFFFFFFF} and tunnel
 * NativeAdrenoABI v2 calls as {0x4E544E4C, abi_method, payload...}. */
#ifndef NATIVE_ADRENO_TUNNEL_H
#define NATIVE_ADRENO_TUNNEL_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

inline constexpr uint32_t NativeAdrenoTunnelMagic = 0x4E544E4Cu;       /* 'NTNL' */
inline constexpr uint32_t NativeAdrenoTunnelProbeMethod = 0xFFFFFFFFu;
inline constexpr size_t NativeAdrenoTunnelHeaderBytes = 8u;

enum NativeAdrenoTunnelKind : uint8_t {
    NativeAdrenoTunnelNone = 0,     /* Not a tunnel envelope; handle as direct selector */
    NativeAdrenoTunnelProbe,        /* Valid {NTNL, 0xFFFFFFFF} selector-discovery probe */
    NativeAdrenoTunnelCall,         /* Valid {NTNL, abi_method, payload...} tunneled call */
    NativeAdrenoTunnelMalformed,    /* Starts with NTNL magic but has invalid probe/OOL framing */
};

struct NativeAdrenoTunnelRequest {
    NativeAdrenoTunnelKind kind;
    uint32_t method;
    const void *payload;
    size_t payload_size;
};

inline NativeAdrenoTunnelRequest nativeAdrenoDecodeTunnel(const void *input, size_t input_size,
                                                          size_t output_size,
                                                          uint32_t scalar_in_count,
                                                          uint32_t scalar_out_count,
                                                          bool has_ool_input,
                                                          bool has_ool_output)
{
    NativeAdrenoTunnelRequest req{NativeAdrenoTunnelNone, 0u, nullptr, 0u};
    if (has_ool_input || !input || input_size < NativeAdrenoTunnelHeaderBytes || scalar_in_count ||
        scalar_out_count) {
        return req;
    }
    uint32_t hdr[2] = {0u, 0u};
    memcpy(hdr, input, sizeof hdr);
    if (hdr[0] != NativeAdrenoTunnelMagic || hdr[1] == 0u) {
        /* hdr[1] == 0 is never a valid ABI method; keep direct selectors immune to
         * 64-bit little-endian values whose lower 32 bits reach 0x4E544E4C (e.g. WaitFence). */
        return req;
    }
    if (hdr[1] == NativeAdrenoTunnelProbeMethod) {
        req.kind = (input_size == NativeAdrenoTunnelHeaderBytes && output_size == 0u && !has_ool_output)
                       ? NativeAdrenoTunnelProbe
                       : NativeAdrenoTunnelMalformed;
        req.method = hdr[1];
        return req;
    }
    if (has_ool_output) {
        req.kind = NativeAdrenoTunnelMalformed;
        req.method = hdr[1];
        return req;
    }
    req.kind = NativeAdrenoTunnelCall;
    req.method = hdr[1];
    req.payload_size = input_size - NativeAdrenoTunnelHeaderBytes;
    req.payload = req.payload_size ? static_cast<const uint8_t *>(input) + NativeAdrenoTunnelHeaderBytes : nullptr;
    return req;
}

#endif
