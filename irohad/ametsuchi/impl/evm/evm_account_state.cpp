/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/impl/evm/evm_account_state.hpp"

#include <cstring>

#include "common/hexutils.hpp"
#include "common/result.hpp"
#include "common/std_format.hpp"
#include "third_party/keccak/ethash/keccak.hpp"

using namespace iroha::ametsuchi;

namespace iroha::ametsuchi::evm {
namespace {

  constexpr char kHexChars[] = "0123456789abcdef";

  std::string bytesToLowerHex(const uint8_t *data, size_t size) {
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
      out.push_back(kHexChars[data[i] >> 4]);
      out.push_back(kHexChars[data[i] & 0xF]);
    }
    return out;
  }

  void setAddressBytes(acm_state::Account &raw, const evmc::address &addr) {
    raw.set_address(reinterpret_cast<const char *>(addr.bytes),
                    20);
  }

  evmc::address toEvmcAddress(const std::string &bytes20) {
    evmc::address addr{};
    if (bytes20.size() >= 20) {
      std::memcpy(addr.bytes, bytes20.data(), 20);
    }
    return addr;
  }

}  // namespace

expected::Result<std::optional<Account>, std::string> loadAccount(
    EvmStorage &storage, const evmc::address &address) {
  auto hex_result = storage.getAccount(addressToHex(address));
  if (!hex_result.has_value()) {
    return iroha::expected::makeError(hex_result.error());
  }
  auto &maybe_hex = hex_result.value();
  if (!maybe_hex.has_value()) {
    return iroha::expected::makeValue(std::optional<Account>{std::nullopt});
  }

  auto bytes_result = iroha::hexstringToBytestringResult(*maybe_hex);
  if (!bytes_result.has_value()) {
    return iroha::expected::makeError(
        std::format("invalid account blob hex: {}", bytes_result.error()));
  }

  acm_state::Account raw;
  if (!raw.ParseFromString(bytes_result.value())) {
    return iroha::expected::makeError("failed to parse account blob");
  }

  Account account;
  account.raw = std::move(raw);
  account.address = toEvmcAddress(account.raw.address());
  account.balance = account.raw.balance();
  account.nonce = account.raw.sequence();
  account.code.assign(account.raw.evm_code().begin(),
                      account.raw.evm_code().end());
  return iroha::expected::makeValue(std::optional<Account>{std::move(account)});
}

expected::Result<void, std::string> saveAccount(EvmStorage &storage,
                                                Account &account) {
  setAddressBytes(account.raw, account.address);
  account.raw.set_sequence(account.nonce);
  account.raw.set_balance(account.balance);
  account.raw.set_evm_code(account.code.data(), account.code.size());

  std::string serialized;
  if (!account.raw.SerializeToString(&serialized)) {
    return iroha::expected::makeError("failed to serialize account");
  }
  return storage.updateAccount(addressToHex(account.address),
                               iroha::bytestringToHexstring(serialized));
}

expected::Result<void, std::string> removeAccount(
    EvmStorage &storage, const evmc::address &address) {
  return storage.removeAccount(addressToHex(address));
}

Account makeAccount(const evmc::address &address) {
  Account account;
  account.address = address;
  account.raw.mutable_permissions()->mutable_base()->set_perms(35840);
  account.raw.mutable_permissions()->mutable_base()->set_set_bit(262143);
  return account;
}

evmc::address addressFromName(std::string_view name) {
  auto hash = ethash::keccak256(
      reinterpret_cast<const uint8_t *>(name.data()), name.size());
  evmc::address addr{};
  std::memcpy(addr.bytes, hash.bytes + 12, 20);
  return addr;
}

evmc::address addressFromNonce(std::string_view nonce_hex) {
  auto bytes = iroha::hexstringToBytestring(nonce_hex);
  auto hash = ethash::keccak256(
      reinterpret_cast<const uint8_t *>(bytes->data()), bytes->size());
  evmc::address addr{};
  std::memcpy(addr.bytes, hash.bytes + 12, 20);
  return addr;
}

evmc::address newContractAddress2(const evmc::address &caller,
                                  const evmc::bytes32 &salt,
                                  const std::vector<uint8_t> &init_code) {
  auto code_hash = ethash::keccak256(init_code.data(), init_code.size());
  std::vector<uint8_t> temp;
  temp.reserve(1 + 20 + 32 + 32);
  temp.push_back(0xFF);
  temp.insert(temp.end(), caller.bytes, caller.bytes + 20);
  temp.insert(temp.end(), salt.bytes, salt.bytes + 32);
  temp.insert(temp.end(), code_hash.bytes, code_hash.bytes + 32);
  auto hash = ethash::keccak256(temp.data(), temp.size());
  evmc::address addr{};
  std::memcpy(addr.bytes, hash.bytes + 12, 20);
  return addr;
}

evmc::address newContractAddress(const evmc::address &caller,
                                 uint64_t nonce) {
  std::vector<uint8_t> temp;
  temp.reserve(20 + 8);
  temp.insert(temp.end(), caller.bytes, caller.bytes + 20);
  for (int i = 7; i >= 0; --i) {
    temp.push_back(static_cast<uint8_t>(nonce >> (8 * i)));
  }
  auto hash = ethash::keccak256(temp.data(), temp.size());
  evmc::address addr{};
  std::memcpy(addr.bytes, hash.bytes, 20);  // Burrow: first 20 bytes
  return addr;
}

std::string addressToHex(const evmc::address &address) {
  return bytesToLowerHex(address.bytes, 20);
}

expected::Result<evmc::address, std::string> addressFromHex(
    std::string_view hex) {
  std::string h(hex);
  if (h.size() > 2 && h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) {
    h = h.substr(2);
  }
  auto bytes = iroha::hexstringToBytestring(h);
  if (!bytes.has_value()) {
    return iroha::expected::makeError("invalid hex address");
  }
  if (bytes->size() != 20) {
    return iroha::expected::makeError(
        std::format("address must be 20 bytes, got {}", bytes->size()));
  }
  evmc::address addr{};
  std::memcpy(addr.bytes, bytes->data(), 20);
  return iroha::expected::makeValue(addr);
}

}  // namespace iroha::ametsuchi::evm
