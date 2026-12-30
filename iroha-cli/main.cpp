/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gflags/gflags.h>
#include <rapidjson/istreamwrapper.h>
#include <rapidjson/rapidjson.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>

#include "backend/protobuf/proto_block_json_converter.hpp"
#include "backend/protobuf/queries/proto_query.hpp"
#include "backend/protobuf/transaction.hpp"
#include "cli_flag_io.hpp"
#include "cli_json_io.hpp"
#include "client.hpp"
#include "common/files.hpp"
#include "common/result.hpp"
#include "common/result_try.hpp"
#include "converters/protobuf/json_proto_converter.hpp"
#include "cryptography/ed25519_sha3_impl/internal/ed25519_impl.hpp"
#include "datetime/time.hpp"
#include "grpc_response_handler.hpp"
#include "interactive/interactive_cli.hpp"
#include "iroha-lib/model/Tx.hpp"
#include "logger/logger.hpp"
#include "logger/logger_manager.hpp"
#include "model/converters/json_transaction_factory.hpp"
#include "model/converters/json_query_factory.hpp"
#include "model/converters/pb_common.hpp"
#include "model/converters/pb_query_factory.hpp"
#include "model/converters/pb_transaction_factory.hpp"
#include "model/utils/genesis.hpp"
#include "model/utils/key_files.hpp"

// Account information
DEFINE_bool(new_account,
            false,
            "Generate and save locally new public/private keys");
DEFINE_string(account_name,
              "",
              "Name of the account. Must be unique in iroha network");
DEFINE_string(pass_phrase, "", "Account pass-phrase");
DEFINE_string(key_path, ".", "Path to user keys");

// Iroha peer to connect with
DEFINE_string(peer_ip, "127.0.0.1", "Address of the Iroha node");
DEFINE_int32(torii_port, 50051, "Port of Iroha's Torii");
DEFINE_string(tls_root_cert, "", "Optional path to PEM root certificate; when set, connections use TLS");

// Send already signed and formed transaction to Iroha peer
DEFINE_string(json_transaction, "", "Transaction in json format");
// Send already signed and formed query to Iroha peer
DEFINE_string(json_query, "", "Query in json format");

// Non-interactive transaction/query building from JSON descriptions.
// Each command/query may use either the interactive "save" JSON format
// ({"command_type": ...} / {"query_type": ...}) or the protobuf JSON
// mapping ({"createAccount": {...}} / {"getAccount": {...}}).
// See --help_commands / --help_queries for the list of accepted types
// and parameters (generated from the protobuf schema).
DEFINE_string(commands,
              "",
              "JSON array of transaction commands to send");
DEFINE_string(commands_file,
              "",
              "Path to a file with a JSON array of transaction commands");
DEFINE_string(query, "", "JSON object describing a query to send");
DEFINE_string(query_file, "", "Path to a file with a JSON query object");
DEFINE_int32(quorum, 1, "Quorum for transactions built with --commands");
DEFINE_bool(help_commands,
            false,
            "List transaction commands and their parameters");
DEFINE_bool(help_queries, false, "List queries and their parameters");

// Genesis block generator:
DEFINE_bool(genesis_block,
            false,
            "Generate genesis block for new Iroha network");
DEFINE_string(genesis_transaction,
              "",
              "File with transaction in json format for the genesis block");
DEFINE_string(peers_address,
              "",
              "File with peers address for new Iroha network");

// Run iroha-cli in interactive mode
DEFINE_bool(interactive, true, "Run iroha-cli in interactive mode");

using namespace iroha::protocol;
using namespace iroha::model::converters;
using namespace iroha_cli::interactive;
namespace fs = std::filesystem;

iroha::keypair_t *makeOldModel(const shared_model::crypto::Keypair &keypair) {
  return new iroha::keypair_t{
      iroha::pubkey_t::from_hexstring(keypair.publicKey()).assumeValue(),
      iroha::privkey_t::from_string(toBinaryString(keypair.privateKey()))
          .assumeValue()};
}

std::optional<iroha_lib::TlsOptions> loadTlsOptions(
    const std::string &cert_path, const logger::LoggerPtr &logger) {
  if (cert_path.empty()) {
    return std::nullopt;
  }
  std::ifstream cert_file(cert_path);
  if (not cert_file.is_open()) {
    logger->error("Cannot open TLS root certificate: {}", cert_path);
    return std::nullopt;
  }
  std::ostringstream pem;
  pem << cert_file.rdbuf();
  iroha_lib::TlsOptions options;
  options.pem_root_certs = pem.str();
  return options;
}

// Interactive saves use protobuf JSON (a nested payload). Older CLI files use
// a flat object; never pass a signed protobuf payload through the legacy model.
template <typename Message, typename LegacyParser>
iroha::expected::Result<Message, std::string> loadSignedJson(
    const std::string &path, LegacyParser parse_legacy) {
  IROHA_EXPECTED_TRY_GET_VALUE(text, iroha::readTextFile(path));
  auto doc = stringToJson(text);
  if (!doc || !doc->IsObject())
    return iroha::expected::makeError("Expected a JSON object in " + path);
  if (doc->HasMember("payload"))
    return shared_model::converters::protobuf::jsonToProto<Message>(std::move(text));
  if (auto message = parse_legacy(*doc))
    return iroha::expected::makeValue(std::move(*message));
  return iroha::expected::makeError("Invalid legacy JSON in " + path);
}

auto loadTransaction(const std::string &path) {
  return loadSignedJson<iroha::protocol::Transaction>(
      path, [](const auto &doc) -> std::optional<iroha::protocol::Transaction> {
        if (auto old = JsonTransactionFactory{}.deserialize(doc))
          return PbTransactionFactory{}.serialize(*old);
        return std::nullopt;
      });
}

int main(int argc, char *argv[]) {
  auto log_manager = std::make_shared<logger::LoggerManagerTree>(
                         logger::LoggerConfig{logger::LogLevel::kInfo,
                                              logger::getDefaultLogPatterns()})
                         ->getChild("CLI");
  const auto logger = log_manager->getChild("Main")->getLogger();
  const auto response_handler_log_manager =
      log_manager->getChild("ResponseHandler");
  const auto pb_qry_factory_log =
      log_manager->getChild("PbQueryFactory")->getLogger();
  const auto json_qry_factory_log =
      log_manager->getChild("JsonQueryFactory")->getLogger();
  const auto keys_manager_log =
      log_manager->getChild("KeysManager")->getLogger();

  // Extract per-command/query flags (--transferAsset, --src_account_id, ...)
  // before gflags parsing; they are removed from argv so gflags only
  // sees its own flags.
  auto flag_extraction =
      iroha_cli::extractCommandLineFlags(argc, argv, logger);
  if (auto e = iroha::expected::resultToOptionalError(flag_extraction)) {
    logger->error("Invalid command line flags: {}", e.value());
    return EXIT_FAILURE;
  }
  const auto &flag_spec = flag_extraction.assumeValue();

  gflags::ParseCommandLineFlags(&argc, &argv, true);
  gflags::ShutDownCommandLineFlags();
  // Generate new genesis block now Iroha network
  if (FLAGS_genesis_block) {
    auto writeGenesisBlock = [&logger](const shared_model::proto::Block &block) {
      // Convert to json
      std::ofstream output_file("genesis.block");
      shared_model::proto::ProtoBlockJsonConverter().serialize(block).match(
          [&logger, &output_file](auto &&json) {
            output_file << std::move(json.value);
            logger->info("File saved to genesis.block");
          },
          [&logger](const auto &error) {
            // should not get here
            logger->error("error while serializing genesis block");
            std::exit(EXIT_FAILURE);
          });
    };

    if (FLAGS_genesis_transaction.empty()) {
      if (FLAGS_peers_address.empty()) {
        logger->error("--peers_address is empty");
        return EXIT_FAILURE;
      }
      iroha_lib::GenesisConfig config;
      config.peer_addresses =
          iroha_lib::readPeersAddresses(FLAGS_peers_address);
      config.keys_directory = FLAGS_key_path;
      auto block = iroha_lib::generateGenesisBlock(config, keys_manager_log);
      if (auto e = iroha::expected::resultToOptionalError(block)) {
        logger->error("Cannot generate genesis block: {}", e.value());
        return EXIT_FAILURE;
      }
      writeGenesisBlock(block.assumeValue());
    } else {
      auto tx = loadTransaction(FLAGS_genesis_transaction);
      if (iroha::expected::hasError(tx)) {
        logger->error("Cannot load genesis transaction: {}", tx.assumeError());
        return EXIT_FAILURE;
      }
      auto block =
          iroha_lib::generateGenesisBlockFromTransactions({tx.assumeValue()});
      if (auto e = iroha::expected::resultToOptionalError(block)) {
        logger->error("Cannot generate genesis block: {}", e.value());
        return EXIT_FAILURE;
      }
      writeGenesisBlock(block.assumeValue());
    }
  }
  // Create new pub/priv key, register in Iroha Network
  else if (FLAGS_new_account) {
    if (FLAGS_account_name.empty()) {
      logger->error("No account name specified");
      return EXIT_FAILURE;
    }
    auto keypair = iroha_lib::createKeyFiles(
        FLAGS_account_name, FLAGS_pass_phrase, "", keys_manager_log);
    if (auto e = iroha::expected::resultToOptionalError(keypair)) {
      logger->error("{}", e.value());
      return EXIT_FAILURE;
    }
    logger->info(
        "Public and private key has been generated in current directory");

  }
  // Send to Iroha Peer json transaction/query
  else if (not FLAGS_json_transaction.empty() or not FLAGS_json_query.empty()) {
    const auto tls = loadTlsOptions(FLAGS_tls_root_cert, logger);
    if (FLAGS_tls_root_cert.size() and not tls) {
      return 1;
    }
    iroha_cli::CliClient client(FLAGS_peer_ip, FLAGS_torii_port, tls);
    iroha_cli::GrpcResponseHandler response_handler(
        response_handler_log_manager);
    if (not FLAGS_json_transaction.empty()) {
      logger->info(
          "Send transaction to {}:{} ", FLAGS_peer_ip, FLAGS_torii_port);
      auto tx = loadTransaction(FLAGS_json_transaction);
      if (iroha::expected::hasError(tx)) {
        logger->error("{}", tx.assumeError());
        return EXIT_FAILURE;
      }
      response_handler.handle(client.sendTx(tx.assumeValue()));
    }
    if (not FLAGS_json_query.empty()) {
      logger->info("Send query to {}:{}", FLAGS_peer_ip, FLAGS_torii_port);
      auto query = loadSignedJson<iroha::protocol::Query>(
          FLAGS_json_query, [&](const auto &doc) -> std::optional<iroha::protocol::Query> {
            if (auto old = JsonQueryFactory(json_qry_factory_log).deserialize(doc))
              if (auto pb = PbQueryFactory(pb_qry_factory_log).serialize(*old))
                return *pb;
            return std::nullopt;
          });
      if (iroha::expected::hasError(query)) {
        logger->error("{}", query.assumeError());
        return EXIT_FAILURE;
      }
      response_handler.handle(client.sendQuery(query.assumeValue()));
    }
  }
  // Non-interactive JSON-driven transaction/query submission
  else if (FLAGS_help_commands or FLAGS_help_queries or
           not FLAGS_commands.empty() or not FLAGS_commands_file.empty() or
           not FLAGS_query.empty() or not FLAGS_query_file.empty() or
           not flag_spec.empty()) {
    const auto help_log = log_manager->getChild("Help")->getLogger();
    if (FLAGS_help_commands) {
      iroha_cli::printCommandHelp(help_log);
      return EXIT_SUCCESS;
    }
    if (FLAGS_help_queries) {
      iroha_cli::printQueryHelp(help_log);
      return EXIT_SUCCESS;
    }

    const auto readSpec = [&logger](const std::string &inline_value,
                                    const std::string &file_value,
                                    const char *what) -> std::string {
      if (not inline_value.empty() && not file_value.empty()) {
        logger->error("Specify either --{} or --{}_file, not both", what,
                      what);
        return {};
      }
      if (not file_value.empty()) {
        std::ifstream file(file_value);
        if (not file) {
          logger->error("Cannot open file '{}'", file_value);
          return {};
        }
        return {std::istreambuf_iterator<char>(file),
                std::istreambuf_iterator<char>()};
      }
      return inline_value;
    };

    const auto commands_json =
        readSpec(FLAGS_commands, FLAGS_commands_file, "commands");
    const auto query_json = readSpec(FLAGS_query, FLAGS_query_file, "query");
    if (commands_json.empty() && query_json.empty() && flag_spec.empty()) {
      logger->error("Nothing to do: provide --commands/--commands_file "
                    "and/or --query/--query_file, or command/query flags "
                    "(see -help_commands/-help_queries)");
      return EXIT_FAILURE;
    }
    if (FLAGS_account_name.empty()) {
      logger->error("Specify your account name (--account_name)");
      return EXIT_FAILURE;
    }

    const auto tls = loadTlsOptions(FLAGS_tls_root_cert, logger);
    if (FLAGS_tls_root_cert.size() and not tls) {
      return 1;
    }
    iroha_cli::CliClient client(FLAGS_peer_ip, FLAGS_torii_port, tls);
    iroha_cli::GrpcResponseHandler response_handler(
        response_handler_log_manager);

    auto keypair = iroha_lib::loadKeyFiles(FLAGS_account_name,
                                            FLAGS_pass_phrase,
                                            FLAGS_key_path,
                                            keys_manager_log);
    if (auto e = iroha::expected::resultToOptionalError(keypair)) {
      logger->error("Keypair error: {}", e.value());
      return EXIT_FAILURE;
    }
    std::unique_ptr<iroha::keypair_t> old_keypair(
        makeOldModel(keypair.assumeValue()));

    // Collect commands from --commands/--commands_file JSON and from
    // per-command flags (--transferAsset --src_account_id=... etc.).
    std::vector<iroha::protocol::Command> all_commands;
    if (not commands_json.empty()) {
      auto commands =
          iroha_cli::commandsFromJson(commands_json,
                                      log_manager->getChild("Commands")
                                          ->getLogger());
      if (auto e = iroha::expected::resultToOptionalError(commands)) {
        logger->error("Cannot parse commands: {}", e.value());
        return EXIT_FAILURE;
      }
      auto parsed = commands.assumeValue();
      all_commands.insert(all_commands.end(),
                          std::make_move_iterator(parsed.begin()),
                          std::make_move_iterator(parsed.end()));
    }
    if (std::any_of(flag_spec.invocations.begin(),
                    flag_spec.invocations.end(),
                    [](const auto &inv) { return not inv.is_query; })) {
      auto flag_commands = iroha_cli::commandsFromFlags(
          flag_spec, log_manager->getChild("Flags")->getLogger());
      if (auto e =
              iroha::expected::resultToOptionalError(flag_commands)) {
        logger->error("Cannot build commands from flags: {}", e.value());
        return EXIT_FAILURE;
      }
      auto parsed = flag_commands.assumeValue();
      all_commands.insert(all_commands.end(),
                          std::make_move_iterator(parsed.begin()),
                          std::make_move_iterator(parsed.end()));
    }

    if (not all_commands.empty()) {
      iroha_lib::Tx tx(FLAGS_account_name,
                       *old_keypair,
                       iroha::time::now(),
                       FLAGS_quorum);
      for (const auto &command : all_commands) {
        tx.addCommand(command);
      }
      const auto signed_tx = tx.signAndAddSignature();
      logger->info("Send transaction to {}:{}", FLAGS_peer_ip,
                   FLAGS_torii_port);
      response_handler.handle(client.sendTx(signed_tx));
    }

    // Collect the query from --query/--query_file JSON or from a
    // per-query flag (--getAccount --account_id=... etc.).
    std::optional<iroha::protocol::Query> parsed_query;
    if (not query_json.empty()) {
      auto query =
          iroha_cli::queryFromJson(query_json,
                                   FLAGS_account_name,
                                   log_manager->getChild("Query")->getLogger());
      if (auto e = iroha::expected::resultToOptionalError(query)) {
        logger->error("Cannot parse query: {}", e.value());
        return EXIT_FAILURE;
      }
      parsed_query = query.assumeValue();
    } else if (std::any_of(flag_spec.invocations.begin(),
                           flag_spec.invocations.end(),
                           [](const auto &inv) { return inv.is_query; })) {
      auto payload = iroha_cli::queryPayloadFromFlags(
          flag_spec, log_manager->getChild("Flags")->getLogger());
      if (auto e = iroha::expected::resultToOptionalError(payload)) {
        logger->error("Cannot build query from flags: {}", e.value());
        return EXIT_FAILURE;
      }
      auto query = iroha_cli::queryFromPayload(
          payload.assumeValue(), FLAGS_account_name);
      if (auto e = iroha::expected::resultToOptionalError(query)) {
        logger->error("Cannot build query: {}", e.value());
        return EXIT_FAILURE;
      }
      parsed_query = query.assumeValue();
    }

    if (parsed_query) {
      // Sign the query (signature was cleared during parsing).
      auto &signed_query = *parsed_query;
      auto signature = iroha::sign(iroha::hash(signed_query).to_string(),
                                   old_keypair->pubkey,
                                   old_keypair->privkey);
      auto *sig = signed_query.mutable_signature();
      sig->set_signature(signature.to_hexstring());
      sig->set_public_key(old_keypair->pubkey.to_hexstring());
      logger->info("Send query to {}:{}", FLAGS_peer_ip, FLAGS_torii_port);
      response_handler.handle(client.sendQuery(signed_query));
    }
  }
  // Run iroha-cli in interactive mode
  else if (FLAGS_interactive) {
    if (FLAGS_account_name.empty()) {
      logger->error("Specify your account name");
      return EXIT_FAILURE;
    }
    fs::path path(FLAGS_key_path);
    if (not fs::exists(path)) {
      logger->error("Path {} not found.", path.string());
      return EXIT_FAILURE;
    }
    auto keypair = iroha_lib::loadKeyFiles(FLAGS_account_name,
                                            FLAGS_pass_phrase,
                                            path.string(),
                                            keys_manager_log);
    if (auto e = iroha::expected::resultToOptionalError(keypair)) {
      logger->error(
          "Keypair error: {}.\n"
          "keypair path: '{}', name: {}. Use --key_path with path of your "
          "keypair. \n"
          "Maybe wrong pass phrase (\"{}\")?",
          e.value(),
          path.string(),
          FLAGS_account_name,
          FLAGS_pass_phrase);
      return EXIT_FAILURE;
    }
    const auto tls = loadTlsOptions(FLAGS_tls_root_cert, logger);
    if (FLAGS_tls_root_cert.size() and not tls) {
      return 1;
    }
    // TODO 13/09/17 grimadas: Init counters from Iroha, or read from disk?
    // IR-334
    InteractiveCli interactiveCli(
        FLAGS_account_name,
        FLAGS_peer_ip,
        FLAGS_torii_port,
        0,
        *std::unique_ptr<iroha::keypair_t>(
            makeOldModel(keypair.assumeValue())),
        response_handler_log_manager,
        pb_qry_factory_log,
        json_qry_factory_log,
        log_manager->getChild("InteractiveCli"),
        tls);
    interactiveCli.run();
  } else {
    logger->error("Invalid flags");
    return EXIT_FAILURE;
  }
  return 0;
}
