/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <string>
#include <vector>

#include "commands.pb.h"
#include "common/result.hpp"
#include "logger/logger_fwd.hpp"
#include "queries.pb.h"

namespace iroha_cli {

  /**
   * Parse a JSON document describing transaction commands.
   *
   * Accepts a JSON array whose elements are either in the
   * interactive-CLI "save" format ({"command_type": "...", ...})
   * or in the protobuf JSON mapping ({"createAccount": {...}}).
   */
  iroha::expected::Result<std::vector<iroha::protocol::Command>,
                          std::string>
  commandsFromJson(const std::string &json, logger::LoggerPtr log);

  /**
   * Parse a JSON document describing a query into an unsigned
   * protocol::Query.
   *
   * Accepts the interactive-CLI "save" format ({"query_type": ...})
   * or the protobuf JSON mapping of Query::Payload
   * ({"getAccount": {...}}). Missing meta fields are filled from
   * `creator_account_id` and the current time; the signature is
   * cleared so the caller can sign the query.
   */
  iroha::expected::Result<iroha::protocol::Query, std::string> queryFromJson(
      const std::string &json,
      const std::string &creator_account_id,
      logger::LoggerPtr log);

  /**
   * Wrap an already-parsed Query::Payload into an unsigned
   * protocol::Query, filling missing meta fields from
   * `creator_account_id` and the current time. The signature is
   * cleared so the caller can sign the query.
   */
  iroha::expected::Result<iroha::protocol::Query, std::string>
  queryFromPayload(iroha::protocol::Query_Payload payload,
                   const std::string &creator_account_id);

  /**
   * Print help for transaction commands and queries generated from
   * the protobuf schema descriptors (single source of truth for the
   * accepted field names).
   */
  void printCommandHelp(logger::LoggerPtr log);
  void printQueryHelp(logger::LoggerPtr log);

}  // namespace iroha_cli
