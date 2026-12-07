/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_AMETSUCHI_EVM_ACCOUNT_STATE_HPP
#define IROHA_AMETSUCHI_EVM_ACCOUNT_STATE_HPP

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <evmc/evmc.hpp>

#include "ametsuchi/evm_storage.hpp"
#include "proto/acm_state.pb.h"
#include "common/result_fwd.hpp"

namespace iroha::ametsuchi::evm {

  /// EVM-facing view of an account stored in EvmStorage.
  /// The raw protobuf blob is kept so unrelated fields (permissions,
  /// public key, metadata) survive a load/save round-trip.
  struct Account {
    evmc::address address{};
    uint64_t balance = 0;
    uint64_t nonce = 0;  // acm Sequence
    std::vector<uint8_t> code;  // EVMCode
    acm_state::Account raw;
  };

  /// Load an account by 20-byte address. Returns std::nullopt when the
  /// account does not exist in storage.
  expected::Result<std::optional<Account>, std::string> loadAccount(
      EvmStorage &storage, const evmc::address &address);

  /// Persist an account (marshals the raw protobuf, hex-encodes, writes
  /// through EvmStorage).
  expected::Result<void, std::string> saveAccount(EvmStorage &storage,
                                                  Account &account);

  /// Remove an account and its key-value storage.
  expected::Result<void, std::string> removeAccount(EvmStorage &storage,
                                                    const evmc::address &address);

  /// Create a fresh account with default permissions (mirrors Burrow's
  /// DefaultAccountPermissions: Perms=35840, SetBit=262143).
  Account makeAccount(const evmc::address &address);

  /// keccak256-based address derivation helpers (Burrow-compatible).
  evmc::address addressFromName(std::string_view name);
  evmc::address addressFromNonce(std::string_view nonce_hex);
  evmc::address newContractAddress2(const evmc::address &caller,
                                    const evmc::bytes32 &salt,
                                    const std::vector<uint8_t> &init_code);
  /// CREATE address: first 20 bytes of keccak256(caller ++ nonce_be64)
  /// (Burrow's NewContractAddress semantics).
  evmc::address newContractAddress(const evmc::address &caller, uint64_t nonce);

  std::string addressToHex(const evmc::address &address);
  expected::Result<evmc::address, std::string> addressFromHex(
      std::string_view hex);

}  // namespace iroha::ametsuchi::evm

#endif  // IROHA_AMETSUCHI_EVM_ACCOUNT_STATE_HPP
