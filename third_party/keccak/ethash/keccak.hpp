// Minimal ethash-compatible keccak256 shim so vendored evmone builds
// without the ethash dependency (evmone only uses ethash::keccak256).
// API-compatible with ethash's hash256 union (has .bytes member).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "keccak256.h"

#ifdef __cplusplus
extern "C" {
#endif

union ethash_hash256
{
    uint64_t word64s[4];
    uint32_t word32s[8];
    uint8_t bytes[32];
    char str[32];
};

#ifdef __cplusplus
}
#endif

namespace ethash
{

using hash256 = ethash_hash256;

inline hash256 keccak256(const uint8_t* data, size_t size) noexcept
{
    hash256 out{};
    const auto h = keccak256::hash(data, size);
    std::memcpy(out.bytes, h.data(), sizeof(out.bytes));
    return out;
}

inline hash256 keccak256(const hash256& input) noexcept
{
    return keccak256(input.bytes, sizeof(input.bytes));
}

}  // namespace ethash
