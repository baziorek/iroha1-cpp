/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_AMETSUCHI_EVM_ONE_VM_CALLER_HPP
#define IROHA_AMETSUCHI_EVM_ONE_VM_CALLER_HPP

#include <optional>
#include <string>

#include "ametsuchi/vm_caller.hpp"

namespace iroha::ametsuchi {

  /// VmCaller implementation backed by evmone.
  ///
  /// Replaces the Burrow+Go bridge: contract deployment and calls are
  /// executed by evmone with state stored through EvmStorage (the
  /// acm.Account protobuf wire format is preserved for compatibility).
  class EvmOneVmCaller : public VmCaller {
   public:
    iroha::expected::Result<std::optional<std::string>, std::string>
    call(std::string const &tx_hash,
         shared_model::interface::types::CommandIndexType cmd_index,
         shared_model::interface::types::EvmCodeHexStringView input,
         shared_model::interface::types::AccountIdType const &caller,
         std::optional<shared_model::interface::types::EvmCalleeHexStringView>
             callee,
         EvmStorage &evm_storage,
         CommandExecutor &command_executor,
         SpecificQueryExecutor &query_executor) const override;
  };

}  // namespace iroha::ametsuchi

#endif  // IROHA_AMETSUCHI_EVM_ONE_VM_CALLER_HPP
