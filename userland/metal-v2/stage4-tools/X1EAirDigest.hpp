#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#else
#include <openssl/evp.h>
#endif

namespace x1e_air {

inline bool digest(const uint8_t *prefix, size_t prefixSize, const uint8_t *payload,
                   size_t payloadSize, uint8_t result[32])
{
    if ((!prefix && prefixSize) || (!payload && payloadSize) || !result)
        return false;
#ifdef __APPLE__
    CC_SHA256_CTX context{};
    auto append = [&](const uint8_t *data, size_t length) {
        while (length) {
            const CC_LONG bytes = length > UINT32_MAX ? UINT32_MAX : static_cast<CC_LONG>(length);
            if (!CC_SHA256_Update(&context, data, bytes))
                return false;
            data += bytes;
            length -= bytes;
        }
        return true;
    };
    return CC_SHA256_Init(&context) && append(prefix, prefixSize) &&
           append(payload, payloadSize) && CC_SHA256_Final(result, &context);
#else
    auto *context = EVP_MD_CTX_new();
    if (!context)
        return false;
    unsigned int bytes = 0;
    const bool ok = EVP_DigestInit_ex(context, EVP_sha256(), nullptr) == 1 &&
                    (!prefixSize || EVP_DigestUpdate(context, prefix, prefixSize) == 1) &&
                    (!payloadSize || EVP_DigestUpdate(context, payload, payloadSize) == 1) &&
                    EVP_DigestFinal_ex(context, result, &bytes) == 1 && bytes == 32;
    EVP_MD_CTX_free(context);
    return ok;
#endif
}

}
