/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_AMETSUCHI_EVM_STATE_HPP
#define IROHA_AMETSUCHI_EVM_STATE_HPP

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include <evmc/evmc.hpp>

#include "ametsuchi/evm_storage.hpp"
#include "ametsuchi/impl/evm/evm_account_state.hpp"
#include "common/result_fwd.hpp"

namespace iroha::ametsuchi::evm {

  struct LogEntry {
    evmc::address address;
    std::vector<uint8_t> data;
    std::vector<evmc::bytes32> topics;
  };

  /// In-memory EVM state layered over EvmStorage.
  ///
  /// Accounts and storage slots are loaded lazily and cached; mutations
  /// are journaled so nested-call frames can be rolled back on REVERT.
  /// Nothing is persisted until commit() is called after a successful
  /// top-level execution.
  class EvmState {
   public:
    explicit EvmState(EvmStorage &storage);

    /// Returns the account if it exists (loads lazily), std::nullopt
    /// otherwise. Result error on storage/parse failures.
    expected::Result<std::optional<Account>, std::string> getAccount(
        const evmc::address &address);

    /// Get-or-create an account entry (for value receivers, CREATE, etc.).
    expected::Result<Account *, std::string> ensureAccount(
        const evmc::address &address);

    /// Mark an account as deleted (SELFDESTRUCT).
    expected::Result<void, std::string> removeAccount(
        const evmc::address &address);

    /// Journal a mutation of account fields (balance, nonce, code).
    /// The account is created via makeAccount() when it does not exist.
    /// `mutator` receives the mutable Account and returns an error to
    /// abort (the journal entry is rolled back immediately).
    using AccountMutator =
        std::function<expected::Result<void, std::string>(Account &)>;
    expected::Result<void, std::string> mutateAccount(
        const evmc::address &address, const AccountMutator &mutator);

    /// Read a 32-byte storage slot (zeros when unset).
    expected::Result<evmc::bytes32, std::string> getStorage(
        const evmc::address &address, const evmc::bytes32 &key);

    /// Write a storage slot (journaled).
    expected::Result<void, std::string> setStorage(
        const evmc::address &address,
        const evmc::bytes32 &key,
        const evmc::bytes32 &value);

    void emitLog(const evmc::address &address,
                 const uint8_t *data,
                 size_t data_size,
                 const evmc::bytes32 topics[],
                 size_t topics_count);

    /// EIP-2929 access tracking (per top-level call).
    evmc_access_status accessAccount(const evmc::address &address);
    evmc_access_status accessStorage(const evmc::address &address,
                                     const evmc::bytes32 &key);

    void prewarm(const evmc::address &address);

    /// Take a journal checkpoint. Also records the current log count so
    /// that revert() truncates logs emitted inside the rolled-back frame.
    size_t checkpoint();
    void revert(size_t checkpoint);

    /// Persist all dirty accounts, storage slots and logs.
    expected::Result<void, std::string> commit();

    const std::vector<LogEntry> &logs() const { return logs_; }

   private:
    struct AccountEntry {
      bool loaded = false;
      bool exists = false;
      bool removed = false;
      bool dirty = false;
      Account account{};
    };

    struct JournalAccount {
      std::string address_hex;
      std::optional<Account> account_before;
      bool exists_before = false;
      bool removed_before = false;
    };

    struct JournalStorage {
      std::string address_hex;
      evmc::bytes32 key{};
      std::optional<evmc::bytes32> previous;
      bool had_overlay_entry = false;
    };

    struct JournalLogMark {
      size_t mark;
    };

    using JournalEntry =
        std::variant<JournalAccount, JournalStorage, JournalLogMark>;

    AccountEntry &entryFor(const evmc::address &address);
    expected::Result<void, std::string> loadEntry(AccountEntry &entry,
                                                  const evmc::address &address);

    EvmStorage &storage_;
    std::unordered_map<std::string, AccountEntry> accounts_;
    std::unordered_map<std::string, evmc::bytes32> storage_overlay_;
    std::vector<LogEntry> logs_;
    std::vector<JournalEntry> journal_;
    std::unordered_set<std::string> accessed_accounts_;
    std::unordered_set<std::string> accessed_storage_;
  };

  std::string storageKey(const evmc::address &address,
                         const evmc::bytes32 &key);

}  // namespace iroha::ametsuchi::evm

#endif  // IROHA_AMETSUCHI_EVM_STATE_HPP
