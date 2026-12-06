/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/impl/evm/evm_state.hpp"

#include <cstring>

#include "common/hexutils.hpp"
#include "common/result.hpp"
#include "common/std_format.hpp"

namespace iroha::ametsuchi::evm {
namespace {

  std::string keyHex(const evmc::bytes32 &b) {
    return iroha::bytestringToHexstring(
        std::string_view{reinterpret_cast<const char *>(b.bytes),
                         32});
  }

  evmc::bytes32 fromHex32(std::string_view hex) {
    evmc::bytes32 out{};
    auto bytes = iroha::hexstringToBytestring(hex);
    if (bytes.has_value() && bytes->size() <= 32) {
      const size_t offset = 32 - bytes->size();
      std::memcpy(out.bytes + offset, bytes->data(), bytes->size());
    }
    return out;
  }

}  // namespace

std::string storageKey(const evmc::address &address,
                       const evmc::bytes32 &key) {
  return addressToHex(address) + ":" + keyHex(key);
}

EvmState::EvmState(EvmStorage &storage) : storage_(storage) {}

EvmState::AccountEntry &EvmState::entryFor(const evmc::address &address) {
  return accounts_[addressToHex(address)];
}

expected::Result<void, std::string> EvmState::loadEntry(
    AccountEntry &entry, const evmc::address &address) {
  if (entry.loaded) {
    return iroha::expected::makeValue();
  }
  entry.loaded = true;
  auto account = loadAccount(storage_, address);
  if (!account.has_value()) {
    return iroha::expected::makeError(account.error());
  }
  if (account.value().has_value()) {
    entry.exists = true;
    entry.account = std::move(account.value().value());
  }
  return iroha::expected::makeValue();
}

expected::Result<std::optional<Account>, std::string> EvmState::getAccount(
    const evmc::address &address) {
  auto &entry = entryFor(address);
  if (auto r = loadEntry(entry, address); !r.has_value()) {
    return iroha::expected::makeError(r.error());
  }
  if (!entry.exists || entry.removed) {
    return iroha::expected::makeValue(
        std::optional<Account>{std::nullopt});
  }
  return iroha::expected::makeValue(
      std::optional<Account>{entry.account});
}

expected::Result<Account *, std::string> EvmState::ensureAccount(
    const evmc::address &address) {
  auto &entry = entryFor(address);
  if (auto r = loadEntry(entry, address); !r.has_value()) {
    return iroha::expected::makeError(r.error());
  }
  if (!entry.exists || entry.removed) {
    journal_.emplace_back(JournalAccount{
        addressToHex(address),
        entry.exists ? std::optional<Account>{entry.account}
                     : std::nullopt,
        entry.exists,
        entry.removed});
    entry.account = makeAccount(address);
    entry.exists = true;
    entry.removed = false;
  }
  return iroha::expected::makeValue(&entry.account);
}

expected::Result<void, std::string> EvmState::mutateAccount(
    const evmc::address &address, const AccountMutator &mutator) {
  auto &entry = entryFor(address);
  if (auto r = loadEntry(entry, address); !r.has_value()) {
    return iroha::expected::makeError(r.error());
  }
  const size_t journal_mark = journal_.size();
  journal_.emplace_back(JournalAccount{
      addressToHex(address),
      entry.exists ? std::optional<Account>{entry.account} : std::nullopt,
      entry.exists,
      entry.removed});
  if (!entry.exists || entry.removed) {
    entry.account = makeAccount(address);
    entry.exists = true;
    entry.removed = false;
  }
  if (auto r = mutator(entry.account); !r.has_value()) {
    journal_.resize(journal_mark);
    return iroha::expected::makeError(r.error());
  }
  return iroha::expected::makeValue();
}

expected::Result<void, std::string> EvmState::removeAccount(
    const evmc::address &address) {
  auto &entry = entryFor(address);
  if (auto r = loadEntry(entry, address); !r.has_value()) {
    return iroha::expected::makeError(r.error());
  }
  if (!entry.exists || entry.removed) {
    return iroha::expected::makeValue();
  }
  journal_.emplace_back(JournalAccount{
      addressToHex(address),
      std::optional<Account>{entry.account},
      entry.exists,
      entry.removed});
  entry.removed = true;
  return iroha::expected::makeValue();
}

expected::Result<evmc::bytes32, std::string> EvmState::getStorage(
    const evmc::address &address, const evmc::bytes32 &key) {
  const std::string sk = storageKey(address, key);
  if (auto it = storage_overlay_.find(sk); it != storage_overlay_.end()) {
    return iroha::expected::makeValue(it->second);
  }
  auto hex_key = keyHex(key);
  auto value = storage_.getStorage(addressToHex(address), hex_key);
  if (!value.has_value()) {
    return iroha::expected::makeError(value.error());
  }
  if (!value.value().has_value()) {
    return iroha::expected::makeValue(evmc::bytes32{});
  }
  return iroha::expected::makeValue(fromHex32(*value.value()));
}

expected::Result<void, std::string> EvmState::setStorage(
    const evmc::address &address,
    const evmc::bytes32 &key,
    const evmc::bytes32 &value) {
  const std::string sk = storageKey(address, key);

  // journal the previous overlay state
  std::optional<evmc::bytes32> before;
  bool existed = false;
  if (auto it = storage_overlay_.find(sk); it != storage_overlay_.end()) {
    before = it->second;
    existed = true;
  }
  journal_.emplace_back(JournalStorage{
      addressToHex(address), key, before, existed});

  storage_overlay_[sk] = value;
  return iroha::expected::makeValue();
}

void EvmState::emitLog(const evmc::address &address,
                       const uint8_t *data,
                       size_t data_size,
                       const evmc::bytes32 topics[],
                       size_t topics_count) {
  LogEntry entry;
  entry.address = address;
  entry.data.assign(data, data + data_size);
  entry.topics.assign(topics, topics + topics_count);
  logs_.push_back(std::move(entry));
}

size_t EvmState::checkpoint() {
  journal_.emplace_back(JournalLogMark{logs_.size()});
  return journal_.size();
}

void EvmState::revert(size_t checkpoint) {
  while (journal_.size() > checkpoint) {
    auto &entry = journal_.back();
    std::visit(
        [this](auto &&e) {
          using T = std::decay_t<decltype(e)>;
          if constexpr (std::is_same_v<T, JournalAccount>) {
            auto &slot = accounts_[e.address_hex];
            slot.loaded = true;
            slot.exists = e.exists_before;
            slot.removed = e.removed_before;
            if (e.account_before.has_value()) {
              slot.account = std::move(*e.account_before);
            }
          } else if constexpr (std::is_same_v<T, JournalStorage>) {
            const std::string sk =
                e.address_hex + ":" + keyHex(e.key);
            if (e.had_overlay_entry) {
              storage_overlay_[sk] = *e.previous;
            } else {
              storage_overlay_.erase(sk);
            }
          } else if constexpr (std::is_same_v<T, JournalLogMark>) {
            logs_.resize(e.mark);
          }
        },
        entry);
    journal_.pop_back();
  }
}

evmc_access_status EvmState::accessAccount(const evmc::address &address) {
  const std::string hex = addressToHex(address);
  if (accessed_accounts_.insert(hex).second) {
    return EVMC_ACCESS_COLD;
  }
  return EVMC_ACCESS_WARM;
}

evmc_access_status EvmState::accessStorage(const evmc::address &address,
                                         const evmc::bytes32 &key) {
  const std::string hex = storageKey(address, key);
  if (accessed_storage_.insert(hex).second) {
    return EVMC_ACCESS_COLD;
  }
  return EVMC_ACCESS_WARM;
}

void EvmState::prewarm(const evmc::address &address) {
  accessed_accounts_.insert(addressToHex(address));
}

expected::Result<void, std::string> EvmState::commit() {
  using namespace iroha::expected;

  auto account_removed = [this](const std::string &addr_hex) {
    auto it = accounts_.find(addr_hex);
    return it != accounts_.end() && it->second.loaded &&
           it->second.removed;
  };

  for (auto &[hex, entry] : accounts_) {
    if (!entry.loaded) {
      continue;
    }
    if (entry.removed) {
      auto addr_res = addressFromHex(hex);
      if (!addr_res.has_value()) {
        return makeError(addr_res.error());
      }
      if (auto r = ::iroha::ametsuchi::evm::removeAccount(
              storage_, addr_res.value());
          !r.has_value()) {
        return makeError(r.error());
      }
    } else if (entry.exists) {
      if (auto r = saveAccount(storage_, entry.account); !r.has_value()) {
        return makeError(r.error());
      }
    }
  }

  for (auto &[sk, value] : storage_overlay_) {
    const auto sep = sk.rfind(':');
    if (sep == std::string::npos) {
      continue;
    }
    const std::string addr_hex = sk.substr(0, sep);
    const std::string k_hex = sk.substr(sep + 1);
    if (account_removed(addr_hex)) {
      continue;
    }
    if (auto r = storage_.setStorage(addr_hex,
                                     k_hex,
                                     keyHex(value));
        !r.has_value()) {
      return makeError(r.error());
    }
  }

  for (const auto &log : logs_) {
    const std::string addr_hex = addressToHex(log.address);
    if (account_removed(addr_hex)) {
      continue;
    }
    const std::string data_hex = iroha::bytestringToHexstring(
        std::string_view{reinterpret_cast<const char *>(log.data.data()),
                         log.data.size()});
    std::vector<std::string> topic_storage;
    topic_storage.reserve(log.topics.size());
    std::vector<std::string_view> topic_views;
    topic_views.reserve(log.topics.size());
    for (const auto &t : log.topics) {
      topic_storage.push_back(keyHex(t));
      topic_views.emplace_back(topic_storage.back());
    }
    if (auto r = storage_.storeLog(addr_hex, data_hex, topic_views);
        !r.has_value()) {
      return makeError(r.error());
    }
  }

  return makeValue();
}

}  // namespace iroha::ametsuchi::evm
