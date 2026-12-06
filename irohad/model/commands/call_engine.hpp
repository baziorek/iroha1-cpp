/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_CALL_ENGINE_HPP
#define IROHA_CALL_ENGINE_HPP

#include <optional>
#include <string>

#include "model/command.hpp"

namespace iroha {
  namespace model {

    /**
     * Provide user's intent for calling the EVM engine:
     * deploy a contract (empty callee) or call a deployed contract
     */
    struct CallEngine : public Command {
      std::string caller;
      std::optional<std::string> callee;
      std::string input;

      bool operator==(const Command &command) const override;

      CallEngine() = default;

      CallEngine(const std::string &caller,
                 const std::optional<std::string> &callee,
                 const std::string &input)
          : caller(caller), callee(callee), input(input) {}
    };
  }  // namespace model
}  // namespace iroha

#endif  // IROHA_CALL_ENGINE_HPP
