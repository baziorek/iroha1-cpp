/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/impl/evm/evm_abi.hpp"

#include <cstring>

#include "common/result.hpp"
#include "common/std_format.hpp"
#include "third_party/keccak/ethash/keccak.hpp"

namespace iroha::ametsuchi::evm {
namespace {

  constexpr size_t kWordSize = 32;

  void appendUint256(std::string &out, uint64_t value) {
    out.append(24, '\0');
    for (int i = 7; i >= 0; --i) {
      out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
    }
  }

  void appendBytesPadded(std::string &out, std::string_view data) {
    out.append(data);
    const size_t pad = (kWordSize - data.size() % kWordSize) % kWordSize;
    out.append(pad, '\0');
  }

  /// Read a 32-byte big-endian word as uint64 (fails if it does not fit).
  expected::Result<uint64_t, std::string> readWord(std::string_view data,
                                                   size_t offset) {
    if (offset + kWordSize > data.size()) {
      return iroha::expected::makeError("abi: truncated word");
    }
    for (size_t i = 0; i < 24; ++i) {
      if (static_cast<uint8_t>(data[offset + i]) != 0) {
        return iroha::expected::makeError("abi: word does not fit uint64");
      }
    }
    uint64_t value = 0;
    for (size_t i = 24; i < kWordSize; ++i) {
      value = (value << 8) | static_cast<uint8_t>(data[offset + i]);
    }
    return iroha::expected::makeValue(value);
  }

  /// Decode a dynamic string located at `offset` (absolute, from start of
  /// the args block). Returns the string and its padded total size.
  expected::Result<std::string, std::string> readString(std::string_view data,
                                                        size_t offset) {
    auto len_res = readWord(data, offset);
    if (!len_res.has_value()) {
      return iroha::expected::makeError(len_res.error());
    }
    const uint64_t len = len_res.value();
    const size_t data_offset = offset + kWordSize;
    if (len > data.size() || data_offset + len > data.size()) {
      return iroha::expected::makeError("abi: string data out of bounds");
    }
    std::string value(data.substr(data_offset, static_cast<size_t>(len)));
    // The Go implementation passed arguments through the C FFI boundary as
    // NUL-terminated strings, so embedded NUL bytes (e.g. from padded ABI
    // encodings) truncated the value. Preserve that behaviour.
    if (const auto nul = value.find('\0'); nul != std::string::npos) {
      value.resize(nul);
    }
    return iroha::expected::makeValue(std::move(value));
  }

}  // namespace

expected::Result<std::vector<std::string>, std::string> decodeStringArgs(
    std::string_view data, size_t count) {
  std::vector<std::string> result;
  result.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    auto off_res = readWord(data, i * kWordSize);
    if (!off_res.has_value()) {
      return iroha::expected::makeError(off_res.error());
    }
    auto str_res = readString(data, static_cast<size_t>(off_res.value()));
    if (!str_res.has_value()) {
      return iroha::expected::makeError(
          std::format("abi: arg {}: {}", i, str_res.error()));
    }
    result.push_back(std::move(str_res.value()));
  }
  return iroha::expected::makeValue(std::move(result));
}

std::string encodeStringReturn(std::string_view value) {
  std::string out;
  out.reserve(kWordSize * 3 + value.size());
  appendUint256(out, kWordSize);  // head: offset to tail
  appendUint256(out, value.size());
  appendBytesPadded(out, value);
  return out;
}

std::string encodeBoolReturn(bool value) {
  std::string out;
  appendUint256(out, value ? 1 : 0);
  return out;
}

std::string encodeStringArrayReturn(const std::vector<std::string> &values) {
  // Burrow native packing for dynamic arrays of strings:
  //   head: offset to tail
  //   tail: length, then for each element (length word + padded data)
  std::string out;
  out.reserve(kWordSize * (2 + values.size() * 2) + 64);
  appendUint256(out, kWordSize);
  appendUint256(out, values.size());
  for (const auto &v : values) {
    appendUint256(out, v.size());
    appendBytesPadded(out, v);
  }
  return out;
}

std::array<uint8_t, 4> functionSelector(std::string_view signature) {
  auto hash = ethash::keccak256(
      reinterpret_cast<const uint8_t *>(signature.data()), signature.size());
  return {hash.bytes[0], hash.bytes[1], hash.bytes[2], hash.bytes[3]};
}

}  // namespace iroha::ametsuchi::evm
