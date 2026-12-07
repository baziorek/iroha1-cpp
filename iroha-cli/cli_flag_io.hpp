/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_CLI_FLAG_IO_HPP
#define IROHA_CLI_FLAG_IO_HPP

#include <map>
#include <string>
#include <vector>

#include "commands.pb.h"
#include "common/result.hpp"
#include "logger/logger_fwd.hpp"
#include "queries.pb.h"

namespace iroha_cli {

  /**
   * A single command or query selected on the command line via its
   * protobuf oneof member flag (e.g. --transferAsset, --getAccount).
   */
  struct FlagInvocation {
    /// protobuf oneof member name, e.g. "transfer_asset"
    std::string name;
    /// protobuf JSON name, e.g. "transferAsset"
    std::string json_name;
    /// true for queries (Query.Payload oneof), false for commands
    bool is_query{false};
  };

  /**
   * Field values collected from --<field_name>=<value> flags.
   * Keyed by protobuf field name; each entry holds all occurrences
   * (repeated flags produce multiple values -> JSON array).
   */
  using FlagFieldValues = std::map<std::string, std::vector<std::string>>;

  struct FlagExtraction {
    std::vector<FlagInvocation> invocations;
    FlagFieldValues field_values;

    bool empty() const { return invocations.empty(); }
  };

  /**
   * Scan argv for command/query invocation flags and their field flags,
   * removing them from argv so gflags only sees its own flags.
   *
   * Recognized flags (only AFTER the first invocation flag; global
   * flags like --account_name must precede them):
   *   --<commandJsonName>        e.g. --transferAsset, --createAccount
   *   --<queryJsonName>          e.g. --getAccount, --getEngineReceipts
   *   --<field_name>=<value>     e.g. --src_account_id=admin@test
   *   --<field_name> <value>     space-separated form also accepted
   *
   * Both the protobuf field name (snake_case) and the protobuf JSON
   * name (camelCase) are accepted for fields and invocations.
   * Message-typed fields take a JSON object as the value.
   * Repeated fields may be given multiple times.
   *
   * Field values apply to every selected invocation whose message has
   * a field with that name; for multi-command transactions with
   * conflicting fields use --commands JSON instead.
   *
   * @param argc/argv modified in place: recognized flags are removed.
   */
  iroha::expected::Result<FlagExtraction, std::string> extractCommandLineFlags(
      int &argc, char **argv, logger::LoggerPtr log);

  /**
   * Build protocol commands from extracted invocations + field values.
   * Field values are translated to protobuf JSON and parsed with
   * protobuf's JSON parser, so the .proto schema stays the single
   * source of truth for names and types.
   */
  iroha::expected::Result<std::vector<iroha::protocol::Command>, std::string>
  commandsFromFlags(const FlagExtraction &extraction,
                    logger::LoggerPtr log);

  /**
   * Build a Query::Payload from extracted query invocations.
   * Exactly one query invocation is allowed.
   */
  iroha::expected::Result<iroha::protocol::Query_Payload, std::string>
  queryPayloadFromFlags(const FlagExtraction &extraction,
                        logger::LoggerPtr log);

}  // namespace iroha_cli

#endif  // IROHA_CLI_FLAG_IO_HPP
