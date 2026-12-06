/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/impl/evm/evm_host.hpp"

#include <algorithm>
#include <cstring>

#include "common/hexutils.hpp"
#include "common/result.hpp"
#include "common/std_format.hpp"
#include "third_party/keccak/ethash/keccak.hpp"

namespace iroha::ametsuchi::evm {
namespace {

  constexpr uint64_t kGasLimit = 1000000;

  evmc::bytes32 emptyCodeHash() {
    auto hash = ethash::keccak256(nullptr, 0);
    evmc::bytes32 out{};
    std::memcpy(out.bytes, hash.bytes, 32);
    return out;
  }

  evmc::bytes32 codeHash(const std::vector<uint8_t> &code) {
    auto hash = ethash::keccak256(code.data(), code.size());
    evmc::bytes32 out{};
    std::memcpy(out.bytes, hash.bytes, 32);
    return out;
  }

  /// Load a uint256be; fails when it does not fit into uint64_t.
  expected::Result<uint64_t, std::string> uint256ToU64(
      const evmc::uint256be &v) {
    for (size_t i = 0; i < 24; ++i) {
      if (v.bytes[i] != 0) {
        return iroha::expected::makeError("value does not fit uint64");
      }
    }
    uint64_t out = 0;
    for (size_t i = 24; i < 32; ++i) {
      out = (out << 8) | v.bytes[i];
    }
    return iroha::expected::makeValue(out);
  }

  /// Minimal RLP encoding of [address, nonce] for CREATE address derivation.
  std::vector<uint8_t> rlpEncodeCreate(const evmc::address &sender,
                                       uint64_t nonce) {
    std::vector<uint8_t> nonce_bytes;
    if (nonce == 0) {
      nonce_bytes.push_back(0x80);
    } else {
      uint64_t n = nonce;
      std::vector<uint8_t> tmp;
      while (n > 0) {
        tmp.insert(tmp.begin(), static_cast<uint8_t>(n & 0xFF));
        n >>= 8;
      }
      if (tmp[0] < 0x80) {
        nonce_bytes.push_back(tmp[0]);
        tmp.erase(tmp.begin());
      }
      if (!tmp.empty()) {
        nonce_bytes.push_back(static_cast<uint8_t>(0x80 + tmp.size()));
        nonce_bytes.insert(nonce_bytes.end(), tmp.begin(), tmp.end());
      }
    }

    std::vector<uint8_t> payload;
    payload.push_back(0x94);  // 0x80 + 20
    payload.insert(payload.end(),
                   sender.bytes,
                   sender.bytes + 20);
    payload.insert(payload.end(),
                   nonce_bytes.begin(),
                   nonce_bytes.end());

    std::vector<uint8_t> out;
    if (payload.size() < 56) {
      out.push_back(static_cast<uint8_t>(0xC0 + payload.size()));
    } else {
      // not reachable for [20-byte addr, <=8-byte nonce]
      out.push_back(0xF8);
      out.push_back(static_cast<uint8_t>(payload.size()));
    }
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
  }

}  // namespace

evmc::address createAddress(const evmc::address &sender, uint64_t nonce) {
  auto rlp = rlpEncodeCreate(sender, nonce);
  auto hash = ethash::keccak256(rlp.data(), rlp.size());
  evmc::address addr{};
  std::memcpy(addr.bytes, hash.bytes + 12, 20);
  return addr;
}

EvmHost::EvmHost(EvmState &state,
                 evmc::VM &vm,
                 evmc_revision revision,
                 const NativeContext &native_ctx,
                 const evmc_tx_context &tx_context)
    : state_(state),
      vm_(vm),
      revision_(revision),
      native_ctx_(native_ctx),
      tx_context_(tx_context) {}

bool EvmHost::account_exists(const evmc::address &addr) const noexcept {
  auto res = state_.getAccount(addr);
  if (!res.has_value()) {
    const_cast<EvmHost *>(this)->error_ = res.error();
    return false;
  }
  return res.value().has_value();
}

evmc::bytes32 EvmHost::get_storage(const evmc::address &addr,
                                   const evmc::bytes32 &key) const
    noexcept {
  auto res = state_.getStorage(addr, key);
  if (!res.has_value()) {
    const_cast<EvmHost *>(this)->error_ = res.error();
    return evmc::bytes32{};
  }
  return res.value();
}

evmc_storage_status EvmHost::set_storage(const evmc::address &addr,
                                         const evmc::bytes32 &key,
                                         const evmc::bytes32 &value) noexcept {
  auto res = state_.setStorage(addr, key, value);
  if (!res.has_value()) {
    error_ = res.error();
    return EVMC_STORAGE_ASSIGNED;
  }
  return EVMC_STORAGE_MODIFIED;
}

evmc::uint256be EvmHost::get_balance(const evmc::address &addr)
    const noexcept {
  auto res = state_.getAccount(addr);
  if (!res.has_value() || !res.value().has_value()) {
    if (!res.has_value()) {
      const_cast<EvmHost *>(this)->error_ = res.error();
    }
    return evmc::uint256be{};
  }
  evmc::uint256be out{};
  const uint64_t balance = res.value()->balance;
  for (size_t i = 0; i < 8; ++i) {
    out.bytes[31 - i] = static_cast<uint8_t>(balance >> (8 * i));
  }
  return out;
}

size_t EvmHost::get_code_size(const evmc::address &addr) const noexcept {
  auto res = state_.getAccount(addr);
  if (!res.has_value() || !res.value().has_value()) {
    return 0;
  }
  return res.value()->code.size();
}

evmc::bytes32 EvmHost::get_code_hash(const evmc::address &addr)
    const noexcept {
  auto res = state_.getAccount(addr);
  if (!res.has_value()) {
    const_cast<EvmHost *>(this)->error_ = res.error();
    return emptyCodeHash();
  }
  if (!res.value().has_value() || res.value()->code.empty()) {
    return emptyCodeHash();
  }
  return codeHash(res.value()->code);
}

size_t EvmHost::copy_code(const evmc::address &addr,
                          size_t code_offset,
                          uint8_t *buffer_data,
                          size_t buffer_size) const noexcept {
  auto res = state_.getAccount(addr);
  if (!res.has_value() || !res.value().has_value()) {
    return 0;
  }
  const auto &code = res.value()->code;
  if (code_offset >= code.size()) {
    return 0;
  }
  const size_t available = code.size() - code_offset;
  const size_t to_copy = std::min(available, buffer_size);
  std::memcpy(buffer_data, code.data() + code_offset, to_copy);
  return to_copy;
}

bool EvmHost::selfdestruct(const evmc::address &addr,
                           const evmc::address &beneficiary) noexcept {
  auto account_res = state_.getAccount(addr);
  if (!account_res.has_value()) {
    error_ = account_res.error();
    return false;
  }
  if (!account_res.value().has_value()) {
    return true;
  }
  const uint64_t balance = account_res.value()->balance;
  if (balance > 0) {
    evmc::uint256be value{};
    for (size_t i = 0; i < 8; ++i) {
      value.bytes[31 - i] = static_cast<uint8_t>(balance >> (8 * i));
    }
    if (auto r = transferValue(addr, beneficiary, value); !r.has_value()) {
      error_ = r.error();
      return false;
    }
  }
  if (auto r = state_.removeAccount(addr); !r.has_value()) {
    error_ = r.error();
    return false;
  }
  return true;
}

void EvmHost::emit_log(const evmc::address &addr,
                       const uint8_t *data,
                       size_t data_size,
                       const evmc::bytes32 topics[],
                       size_t topics_count) noexcept {
  state_.emitLog(addr, data, data_size, topics, topics_count);
}

evmc_access_status EvmHost::access_account(const evmc::address &addr)
    noexcept {
  return state_.accessAccount(addr);
}

evmc_access_status EvmHost::access_storage(const evmc::address &addr,
                                           const evmc::bytes32 &key)
    noexcept {
  return state_.accessStorage(addr, key);
}

evmc_tx_context EvmHost::get_tx_context() const noexcept {
  return tx_context_;
}

evmc::bytes32 EvmHost::get_block_hash(int64_t block_number) const noexcept {
  // Mirrors the Burrow chain stub: only height 0 exists, encoded as
  // big-endian uint64 in the last 8 bytes.
  evmc::bytes32 out{};
  if (block_number == 0) {
    return out;
  }
  return out;
}

expected::Result<void, std::string> EvmHost::transferValue(
    const evmc::address &from,
    const evmc::address &to,
    const evmc::uint256be &value) {
  auto amount = uint256ToU64(value);
  if (!amount.has_value()) {
    return iroha::expected::makeError(amount.error());
  }
  if (amount.value() == 0 || from == to) {
    return iroha::expected::makeValue();
  }
  auto from_res = state_.getAccount(from);
  if (!from_res.has_value()) {
    return iroha::expected::makeError(from_res.error());
  }
  if (!from_res.value().has_value() ||
      from_res.value()->balance < amount.value()) {
    return iroha::expected::makeError("insufficient balance");
  }
  const uint64_t v = amount.value();
  if (auto r = state_.mutateAccount(
          from,
          [v](Account &acc) -> expected::Result<void, std::string> {
            acc.balance -= v;
            return iroha::expected::makeValue();
          });
      !r.has_value()) {
    return iroha::expected::makeError(r.error());
  }
  return state_.mutateAccount(
      to,
      [v](Account &acc) -> expected::Result<void, std::string> {
        acc.balance += v;
        return iroha::expected::makeValue();
      });
}

evmc::Result EvmHost::call(const evmc_message &msg) noexcept {
  if (!error_.empty()) {
    return evmc::Result(EVMC_FAILURE, 0);
  }
  switch (msg.kind) {
    case EVMC_CALL:
    case EVMC_CALLCODE:
    case EVMC_DELEGATECALL:
      return executeMessage(msg);
    case EVMC_CREATE:
    case EVMC_CREATE2:
      return executeCreate(msg);
    default:
      return evmc::Result(EVMC_FAILURE, 0);
  }
}

evmc::Result EvmHost::executeMessage(const evmc_message &msg) noexcept {
  const auto code_address_hex = addressToHex(msg.code_address);
  if (isNativeContractAddress(code_address_hex)) {
    return executeNativeCall(msg);
  }

  // Value transfer for plain CALL only (STATICCALL never carries value,
  // CALLCODE/DELEGATECALL carry only apparent value).
  if (msg.kind == EVMC_CALL && (msg.flags & EVMC_STATIC) == 0) {
    if (auto r = transferValue(msg.sender, msg.recipient, msg.value);
        !r.has_value()) {
      // Frame is not entered; report success so the parent pushes 0.
      return evmc::Result(EVMC_SUCCESS, msg.gas);
    }
  }

  auto account_res = state_.getAccount(msg.code_address);
  if (!account_res.has_value()) {
    error_ = account_res.error();
    return evmc::Result(EVMC_FAILURE, 0);
  }
  if (!account_res.value().has_value() ||
      account_res.value()->code.empty()) {
    // Calling an account without code succeeds with empty output.
    return evmc::Result(EVMC_SUCCESS, msg.gas);
  }

  const auto &code = account_res.value()->code;

  auto cp = state_.checkpoint();
  auto result = vm_.execute(evmc::Host::get_interface(),
                            to_context(),
                            revision_,
                            msg,
                            code.data(),
                            code.size());
  if (result.status_code != EVMC_SUCCESS) {
    state_.revert(cp);
  }
  return result;
}

evmc::Result EvmHost::executeCreate(const evmc_message &msg) noexcept {
  const auto cp = state_.checkpoint();

  auto sender_res = state_.getAccount(msg.sender);
  if (!sender_res.has_value()) {
    error_ = sender_res.error();
    state_.revert(cp);
    return evmc::Result(EVMC_FAILURE, 0);
  }
  const uint64_t sender_nonce =
      sender_res.value().has_value() ? sender_res.value()->nonce : 0;

  evmc::address new_address{};
  if (msg.kind == EVMC_CREATE2) {
    new_address = newContractAddress2(msg.sender, msg.create2_salt,
                                      std::vector<uint8_t>(
                                          msg.input_data,
                                          msg.input_data + msg.input_size));
  } else {
    new_address = createAddress(msg.sender, sender_nonce);
  }

  // nonce bump on the creator (EIP-161)
  if (auto r = state_.mutateAccount(
          msg.sender,
          [sender_nonce](Account &acc)
              -> expected::Result<void, std::string> {
            acc.nonce = sender_nonce + 1;
            return iroha::expected::makeValue();
          });
      !r.has_value()) {
    error_ = r.error();
    state_.revert(cp);
    return evmc::Result(EVMC_FAILURE, 0);
  }

  // create the account shell with nonce = 1
  if (auto r = state_.mutateAccount(
          new_address,
          [](Account &acc) -> expected::Result<void, std::string> {
            acc.nonce = 1;
            return iroha::expected::makeValue();
          });
      !r.has_value()) {
    error_ = r.error();
    state_.revert(cp);
    return evmc::Result(EVMC_FAILURE, 0);
  }

  if (auto r = transferValue(msg.sender, new_address, msg.value);
      !r.has_value()) {
    state_.revert(cp);
    return evmc::Result(EVMC_SUCCESS, msg.gas);
  }

  const std::vector<uint8_t> init_code(msg.input_data,
                                       msg.input_data + msg.input_size);
  if (init_code.empty()) {
    // Empty init code creates an empty account.
    return evmc::Result(EVMC_SUCCESS,
                        msg.gas,
                        0,
                        new_address);
  }

  evmc_message exec_msg = msg;
  exec_msg.kind = EVMC_CALL;
  exec_msg.recipient = new_address;
  exec_msg.sender = msg.sender;
  exec_msg.input_data = nullptr;
  exec_msg.input_size = 0;
  exec_msg.code_address = new_address;

  const auto exec_cp = state_.checkpoint();
  auto result = vm_.execute(evmc::Host::get_interface(),
                            to_context(),
                            revision_,
                            exec_msg,
                            init_code.data(),
                            init_code.size());
  if (result.status_code != EVMC_SUCCESS) {
    state_.revert(exec_cp);
    state_.revert(cp);
    return result;
  }

  // store runtime code
  const std::vector<uint8_t> runtime_code(result.output_data,
                                          result.output_data +
                                              result.output_size);
  if (auto r = state_.mutateAccount(
          new_address,
          [&runtime_code](Account &acc)
              -> expected::Result<void, std::string> {
            acc.code = runtime_code;
            return iroha::expected::makeValue();
          });
      !r.has_value()) {
    error_ = r.error();
    state_.revert(exec_cp);
    state_.revert(cp);
    return evmc::Result(EVMC_FAILURE, 0);
  }

  return evmc::Result(EVMC_SUCCESS,
                      result.gas_left,
                      result.gas_refund,
                      new_address);
}

evmc::Result EvmHost::executeNativeCall(const evmc_message &msg) noexcept {
  const std::string_view input(
      reinterpret_cast<const char *>(msg.input_data), msg.input_size);
  auto out = callNative(native_ctx_, input);
  if (!out.has_value()) {
    // Native errors revert the call frame like a Solidity revert.
    const std::string &err = out.error();
    return evmc::Result(EVMC_REVERT,
                        msg.gas,
                        0,
                        reinterpret_cast<const uint8_t *>(err.data()),
                        err.size());
  }
  const std::string &encoded = out.value();
  if (encoded.empty()) {
    return evmc::Result(EVMC_SUCCESS, msg.gas);
  }
  return evmc::Result(EVMC_SUCCESS,
                      msg.gas,
                      0,
                      reinterpret_cast<const uint8_t *>(encoded.data()),
                      encoded.size());
}

}  // namespace iroha::ametsuchi::evm
