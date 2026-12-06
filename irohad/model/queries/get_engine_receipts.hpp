/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_GET_ENGINE_RECEIPTS_HPP
#define IROHA_GET_ENGINE_RECEIPTS_HPP

#include <string>

#include "model/query.hpp"

namespace iroha {
  namespace model {

    /**
     * Query for getting EVM engine receipts of a transaction
     */
    struct GetEngineReceipts : Query {
      /**
       * Transaction hash (hex string without 0x prefix)
       */
      std::string tx_hash{};
    };
  }  // namespace model
}  // namespace iroha

#endif  // IROHA_GET_ENGINE_RECEIPTS_HPP
