/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_AMETSUCHI_EVM_ABI_HPP
#define IROHA_AMETSUCHI_EVM_ABI_HPP

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common/result_fwd.hpp"

namespace iroha::ametsuchi::evm {

  /// Minimal Solidity-ABI codec covering the subset used by the Iroha
  /// native contract: dynamic `string` arguments and `string` / `bool` /
  /// `string[]` return values (the latter in Burrow's native packing
  /// format, kept for wire compatibility).

  /// Decode `count` ABI-encoded dynamic string arguments. `data` must
  /// start right after the 4-byte function selector.
  expected::Result<std::vector<std::string>, std::string> decodeStringArgs(
      std::string_view data, size_t count);

  /// Encode a single dynamic `string` return value.
  std::string encodeStringReturn(std::string_view value);

  /// Encode a single `bool` return value.
  std::string encodeBoolReturn(bool value);

  /// Encode a single dynamic `string[]` return value using Burrow's
  /// packing: offset, length, then per-element (length + padded data)
  /// with no per-element offsets.
  std::string encodeStringArrayReturn(const std::vector<std::string> &values);

  /// First 4 bytes of keccak256(signature) — the Solidity function selector.
  std::array<uint8_t, 4> functionSelector(std::string_view signature);

}  // namespace iroha::ametsuchi::evm

#endif  // IROHA_AMETSUCHI_EVM_ABI_HPP
