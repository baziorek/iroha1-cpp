/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_AMETSUCHI_EVM_IROHA_NATIVE_HPP
#define IROHA_AMETSUCHI_EVM_IROHA_NATIVE_HPP

#include <string>
#include <string_view>

#include "common/result_fwd.hpp"

namespace iroha::ametsuchi {
  class CommandExecutor;
  class SpecificQueryExecutor;
}

namespace iroha::ametsuchi::evm {

  /// Context needed to serve native-contract calls: direct access to the
  /// command and query executors plus the Iroha account id of the caller
  /// (equivalent of the `iroha.Caller` global in the Go implementation).
  struct NativeContext {
    CommandExecutor &command_executor;
    SpecificQueryExecutor &query_executor;
    std::string caller_account_id;
  };

  /// The reserved address of the Iroha native (service) contract.
  /// Checks must be done case-insensitively on the hex representation.
  bool isNativeContractAddress(std::string_view hex_address);

  /// Dispatch a call to the native contract.
  /// `input` is the calldata *after* the 4-byte function selector.
  /// Returns the ABI-encoded return value, or an error string.
  expected::Result<std::string, std::string> callNative(
      const NativeContext &ctx, std::string_view input);

}  // namespace iroha::ametsuchi::evm

#endif  // IROHA_AMETSUCHI_EVM_IROHA_NATIVE_HPP
