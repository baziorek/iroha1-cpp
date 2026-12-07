// Keccak-256 (legacy Keccak padding 0x01, as used by Ethereum).
// Public domain. Keccak-f[1600] permutation adapted from tiny_sha3
// by Markku-Juhani O. Saarinen <mjos@iki.fi>.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace keccak256 {
namespace detail {

inline uint64_t load64(const uint8_t *p) {
  uint64_t v;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

inline void store64(uint8_t *p, uint64_t v) {
  std::memcpy(p, &v, sizeof(v));
}

inline uint64_t rotl(uint64_t x, int n) {
  return (x << n) | (x >> (64 - n));
}

inline void keccakf(uint64_t st[25]) {
  static const uint64_t rndc[24] = {
      0x0000000000000001ULL, 0x0000000000008082ULL,
      0x800000000000808aULL, 0x8000000080008000ULL,
      0x000000000000808bULL, 0x0000000080000001ULL,
      0x8000000080008081ULL, 0x8000000000008009ULL,
      0x000000000000008aULL, 0x0000000000000088ULL,
      0x0000000080008009ULL, 0x000000008000000aULL,
      0x000000008000808bULL, 0x800000000000008bULL,
      0x8000000000008089ULL, 0x8000000000008003ULL,
      0x8000000000008002ULL, 0x8000000000000080ULL,
      0x000000000000800aULL, 0x800000008000000aULL,
      0x8000000080008081ULL, 0x8000000000008080ULL,
      0x0000000080000001ULL, 0x8000000080008008ULL};
  static const int rotc[24] = {1,  3,  6,  10, 15, 21, 28, 36,
                               45, 55, 2,  14, 27, 41, 56, 8,
                               25, 43, 62, 18, 39, 61, 20, 44};
  static const int piln[24] = {10, 7,  11, 17, 18, 3,  5,  16,
                               8,  21, 24, 4,  15, 23, 19, 13,
                               12, 2,  20, 14, 22, 9,  6,  1};

  for (int r = 0; r < 24; r++) {
    uint64_t bc[5];
    for (int i = 0; i < 5; i++)
      bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
    for (int i = 0; i < 5; i++) {
      const uint64_t t = bc[(i + 4) % 5] ^ rotl(bc[(i + 1) % 5], 1);
      for (int j = 0; j < 25; j += 5)
        st[j + i] ^= t;
    }
    uint64_t t = st[1];
    for (int i = 0; i < 24; i++) {
      const int j = piln[i];
      const uint64_t tmp = st[j];
      st[j] = rotl(t, rotc[i]);
      t = tmp;
    }
    for (int j = 0; j < 25; j += 5) {
      for (int i = 0; i < 5; i++)
        bc[i] = st[j + i];
      for (int i = 0; i < 5; i++)
        st[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
    }
    st[0] ^= rndc[r];
  }
}

}  // namespace detail

/// Keccak-256 of `size` bytes at `data` (Ethereum variant, domain 0x01).
inline std::array<uint8_t, 32> hash(const uint8_t *data, size_t size) {
  constexpr size_t kRate = 136;  // 200 - 2*32
  uint64_t st[25] = {};

  size_t offset = 0;
  while (size - offset >= kRate) {
    for (size_t i = 0; i < kRate / 8; i++)
      st[i] ^= detail::load64(data + offset + 8 * i);
    detail::keccakf(st);
    offset += kRate;
  }

  uint8_t block[kRate] = {};
  const size_t tail = size - offset;
  std::memcpy(block, data + offset, tail);
  block[tail] ^= 0x01;
  block[kRate - 1] ^= 0x80;
  for (size_t i = 0; i < kRate / 8; i++)
    st[i] ^= detail::load64(block + 8 * i);
  detail::keccakf(st);

  std::array<uint8_t, 32> out{};
  for (size_t i = 0; i < 4; i++)
    detail::store64(out.data() + 8 * i, st[i]);
  return out;
}

}  // namespace keccak256
