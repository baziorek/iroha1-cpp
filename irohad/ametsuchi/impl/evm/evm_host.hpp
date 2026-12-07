/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_AMETSUCHI_EVM_HOST_HPP
#define IROHA_AMETSUCHI_EVM_HOST_HPP

#include <cstdint>
#include <string>

#include <evmc/evmc.hpp>

#include "ametsuchi/impl/evm/evm_state.hpp"
#include "ametsuchi/impl/evm/iroha_native.hpp"

namespace iroha::ametsuchi::evm {

  /// evmc::Host implementation executing EVM messages on top of EvmState.
  ///
  /// Nested calls (CALL/DELEGATECALL/CALLCODE/CREATE/CREATE2) are executed
  /// recursively through the same evmone VM instance; state mutations are
  /// journaled and rolled back when a frame does not end in EVMC_SUCCESS.
  /// Calls into the reserved Iroha native-contract address are dispatched
  /// to the native function table instead of EVM bytecode.
  class EvmHost : public evmc::Host {
   public:
    EvmHost(EvmState &state,
            evmc::VM &vm,
            evmc_revision revision,
            const NativeContext &native_ctx,
            const evmc_tx_context &tx_context);

    // ---- evmc::HostInterface -------------------------------------
    bool account_exists(const evmc::address &addr) const noexcept override;
    evmc::bytes32 get_storage(const evmc::address &addr,
                              const evmc::bytes32 &key) const noexcept
        override;
    evmc_storage_status set_storage(const evmc::address &addr,
                                    const evmc::bytes32 &key,
                                    const evmc::bytes32 &value) noexcept
        override;
    evmc::uint256be get_balance(const evmc::address &addr)
        const noexcept override;
    size_t get_code_size(const evmc::address &addr) const noexcept override;
    evmc::bytes32 get_code_hash(const evmc::address &addr)
        const noexcept override;
    size_t copy_code(const evmc::address &addr,
                     size_t code_offset,
                     uint8_t *buffer_data,
                     size_t buffer_size) const noexcept override;
    bool selfdestruct(const evmc::address &addr,
                      const evmc::address &beneficiary) noexcept override;
    evmc::Result call(const evmc_message &msg) noexcept override;
    evmc_tx_context get_tx_context() const noexcept override;
    evmc::bytes32 get_block_hash(int64_t block_number) const noexcept
        override;
    void emit_log(const evmc::address &addr,
                  const uint8_t *data,
                  size_t data_size,
                  const evmc::bytes32 topics[],
                  size_t topics_count) noexcept override;
    evmc_access_status access_account(const evmc::address &addr) noexcept
        override;
    evmc_access_status access_storage(const evmc::address &addr,
                                      const evmc::bytes32 &key) noexcept
        override;

    /// First storage/host error encountered (empty when none).
    const std::string &error() const { return error_; }

   private:
    evmc::Result executeMessage(const evmc_message &msg) noexcept;
    evmc::Result executeCreate(const evmc_message &msg) noexcept;
    evmc::Result executeNativeCall(const evmc_message &msg) noexcept;
    expected::Result<void, std::string> transferValue(
        const evmc::address &from,
        const evmc::address &to,
        const evmc::uint256be &value);

    EvmState &state_;
    evmc::VM &vm_;
    evmc_revision revision_;
    const NativeContext &native_ctx_;
    evmc_tx_context tx_context_{};
    std::string error_;
  };

  /// Standard EVM CREATE address: last 20 bytes of
  /// keccak256(rlp([sender, nonce])).
  evmc::address createAddress(const evmc::address &sender, uint64_t nonce);

}  // namespace iroha::ametsuchi::evm

#endif  // IROHA_AMETSUCHI_EVM_HOST_HPP
