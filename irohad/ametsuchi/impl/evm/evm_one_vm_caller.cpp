/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/impl/evm/evm_one_vm_caller.hpp"

#include <evmone/evmone.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <vector>

#include "ametsuchi/command_executor.hpp"
#include "ametsuchi/specific_query_executor.hpp"
#include "common/hexutils.hpp"
#include "common/result.hpp"
#include "common/std_format.hpp"
#include "ametsuchi/impl/evm/evm_account_state.hpp"
#include "ametsuchi/impl/evm/evm_host.hpp"
#include "ametsuchi/impl/evm/evm_state.hpp"
#include "ametsuchi/impl/evm/iroha_native.hpp"

using namespace iroha::ametsuchi;

namespace iroha::ametsuchi::evm {
namespace {

  constexpr uint64_t kGasLimit = 1000000;

  std::string toUpperHex(const evmc::address &address) {
    std::string hex = addressToHex(address);
    for (auto &c : hex) {
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return hex;
  }

  evmc_message makeMessage(evmc_call_kind kind,
                           const evmc::address &sender,
                           const evmc::address &recipient,
                           const uint8_t *input,
                           size_t input_size,
                           int64_t gas = kGasLimit) {
    evmc_message msg{};
    msg.kind = kind;
    msg.flags = 0;
    msg.depth = 0;
    msg.gas = gas;
    msg.recipient = recipient;
    msg.sender = sender;
    msg.input_data = input;
    msg.input_size = input_size;
    msg.value = evmc::uint256be{};
    msg.code_address = recipient;
    return msg;
  }

}  // namespace
}  // namespace iroha::ametsuchi::evm

using namespace iroha::ametsuchi::evm;

iroha::expected::Result<std::optional<std::string>, std::string>
EvmOneVmCaller::call(
    std::string const &tx_hash,
    shared_model::interface::types::CommandIndexType cmd_index,
    shared_model::interface::types::EvmCodeHexStringView input,
    shared_model::interface::types::AccountIdType const &caller,
    std::optional<shared_model::interface::types::EvmCalleeHexStringView>
        callee,
    EvmStorage &evm_storage,
    CommandExecutor &command_executor,
    SpecificQueryExecutor &query_executor) const {
  using namespace iroha::expected;

  // Decode hex input
  auto input_bytes_res = iroha::hexstringToBytestringResult(
      static_cast<std::string_view const &>(input));
  if (!input_bytes_res.has_value()) {
    return makeError(std::format("invalid input hex: {}",
                                 input_bytes_res.error()));
  }
  const std::string input_bytes = std::move(input_bytes_res.value());

  EvmState state(evm_storage);
  evmc::VM vm(evmc_create_evmone());
  if (!vm) {
    return makeError("failed to create evmone VM");
  }

  NativeContext native_ctx{command_executor, query_executor,
                           std::string(caller)};

  evmc_tx_context tx_ctx{};
  tx_ctx.tx_origin = addressFromName(std::string(caller));

  EvmHost host(state, vm, EVMC_SHANGHAI, native_ctx, tx_ctx);

  // EVM caller address derived from the Iroha account id (same as
  // Burrow's native.AddressFromName).
  const evmc::address caller_addr = addressFromName(std::string(caller));

  // Auto-create the caller account and the global permissions account,
  // mirroring the Go VmCall prologue.
  if (auto r = state.ensureAccount(caller_addr); !r.has_value()) {
    return makeError(r.error());
  }
  static const evmc::address kZeroAddress{};
  // The Go code overwrote the global-permissions account unconditionally
  // on every call — reset it fully here as well.
  if (auto r = state.mutateAccount(
          kZeroAddress,
          [](Account &acc) -> Result<void, std::string> {
            const auto addr = acc.address;
            acc = makeAccount(addr);
            acc.balance = 999999;
            return makeValue();
          });
      !r.has_value()) {
    return makeError(r.error());
  }

  // EIP-2929 pre-warm: sender and recipient
  state.prewarm(caller_addr);

  if (!callee.has_value()) {
    // ---- contract deployment ----
    std::string nonce = tx_hash;
    nonce.append(numToHexstring(cmd_index));
    const evmc::address deploy_addr = addressFromNonce(nonce);

    auto existing = state.getAccount(deploy_addr);
    if (!existing.has_value()) {
      return makeError(existing.error());
    }
    if (existing.value().has_value()) {
      return makeError(std::format(
          "Account already exists at address {}",
          toUpperHex(deploy_addr)));
    }

    // create account shell (nonce = 1 per EIP-161)
    if (auto r = state.mutateAccount(
            deploy_addr,
            [](Account &acc) -> Result<void, std::string> {
              acc.nonce = 1;
              return makeValue();
            });
        !r.has_value()) {
      return makeError(r.error());
    }
    state.prewarm(deploy_addr);

    auto msg = makeMessage(EVMC_CALL,
                           caller_addr,
                           deploy_addr,
                           reinterpret_cast<const uint8_t *>(
                               input_bytes.data()),
                           input_bytes.size());
    // deployment input is the init code; recipient sees empty calldata
    msg.input_data = nullptr;
    msg.input_size = 0;

    auto result = vm.execute(evmc::Host::get_interface(),
                             host.to_context(),
                             EVMC_SHANGHAI,
                             msg,
                             reinterpret_cast<const uint8_t *>(
                                 input_bytes.data()),
                             input_bytes.size());

    if (result.status_code != EVMC_SUCCESS) {
      return makeError(std::format(
          "Error deploying smart contract at address {}: execution {}",
          toUpperHex(deploy_addr),
          result.status_code == EVMC_REVERT ? "reverted"
                                            : "failed"));
    }

    const std::vector<uint8_t> runtime_code(result.output_data,
                                            result.output_data +
                                                result.output_size);
    if (auto r = state.mutateAccount(
            deploy_addr,
            [&runtime_code](Account &acc)
                -> Result<void, std::string> {
              acc.code = runtime_code;
              return makeValue();
            });
        !r.has_value()) {
      return makeError(r.error());
    }

    if (!host.error().empty()) {
      return makeError(host.error());
    }
    if (auto r = state.commit(); !r.has_value()) {
      return makeError(r.error());
    }
    // Burrow returned the address as uppercase hex
    return makeValue(std::optional<std::string>{toUpperHex(deploy_addr)});
  }

  // ---- contract call ----
  auto callee_addr_res = addressFromHex(
      static_cast<std::string_view const &>(callee.value()));
  if (!callee_addr_res.has_value()) {
    return makeError("Invalid callee address");
  }
  const evmc::address callee_addr = callee_addr_res.value();

  if (isNativeContractAddress(addressToHex(callee_addr))) {
    return makeError(std::format(
        "The callee address {} is reserved for a native contract and "
        "cannot be called directly",
        toUpperHex(callee_addr)));
  }

  auto callee_account = state.getAccount(callee_addr);
  if (!callee_account.has_value()) {
    return makeError(callee_account.error());
  }
  if (!callee_account.value().has_value()) {
    return makeError(std::format(
        "Contract account does not exists at address {}",
        toUpperHex(callee_addr)));
  }

  state.prewarm(callee_addr);

  auto msg = makeMessage(EVMC_CALL,
                         caller_addr,
                         callee_addr,
                         reinterpret_cast<const uint8_t *>(input_bytes.data()),
                         input_bytes.size());
  msg.code_address = callee_addr;

  auto result = vm.execute(evmc::Host::get_interface(),
                           host.to_context(),
                           EVMC_SHANGHAI,
                           msg,
                           callee_account.value()->code.data(),
                           callee_account.value()->code.size());

  if (result.status_code != EVMC_SUCCESS) {
    if (!host.error().empty()) {
      return makeError(host.error());
    }
    return makeError(std::format(
        "Error calling smart contract at address {}: execution {}",
        toUpperHex(callee_addr),
        result.status_code == EVMC_REVERT ? "reverted" : "failed"));
  }

  if (!host.error().empty()) {
    return makeError(host.error());
  }
  if (auto r = state.commit(); !r.has_value()) {
    return makeError(r.error());
  }

  if (result.output_size == 0) {
    return makeValue(std::optional<std::string>{std::nullopt});
  }
  return makeValue(std::optional<std::string>{iroha::bytestringToHexstring(
      std::string_view{reinterpret_cast<const char *>(result.output_data),
                       result.output_size})});
}
