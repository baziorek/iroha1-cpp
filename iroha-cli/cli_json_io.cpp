/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cli_json_io.hpp"

#include <google/protobuf/util/json_util.h>

#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include "datetime/time.hpp"
#include "logger/logger.hpp"
#include "model/converters/json_command_factory.hpp"
#include "model/converters/json_query_factory.hpp"
#include "model/converters/pb_command_factory.hpp"
#include "model/converters/pb_query_factory.hpp"

namespace iroha_cli {

  namespace {

    using rapidjson::Document;
    using rapidjson::Value;

    /// Serialize a rapidjson value back to a JSON string.
    std::string stringifyJson(const Value &value) {
      rapidjson::StringBuffer buffer;
      rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
      value.Accept(writer);
      return buffer.GetString();
    }

    /// Convert a protobuf field to a readable type name.
    std::string fieldTypeName(
        const google::protobuf::FieldDescriptor *field) {
      switch (field->type()) {
        case google::protobuf::FieldDescriptor::TYPE_MESSAGE:
          return std::string(field->message_type()->full_name());
        case google::protobuf::FieldDescriptor::TYPE_ENUM:
          return std::string(field->enum_type()->full_name());
        default:
          return std::string(google::protobuf::FieldDescriptor::TypeName(field->type()));
      }
    }

    /// Print one oneof member (command or query) with its fields.
    void printOneofMember(logger::LoggerPtr log,
                          const google::protobuf::FieldDescriptor *field) {
      log->info("  --{}", std::string(field->json_name()));
      if (field->json_name() != field->name()) {
        log->info("      (alias: --{})", std::string(field->name()));
      }
      const auto *message = field->message_type();
      if (message == nullptr) {
        return;
      }
      for (int i = 0; i < message->field_count(); ++i) {
        const auto *sub = message->field(i);
        std::string type = fieldTypeName(sub);
        if (sub->is_repeated()) {
          type = "repeated " + type;
        }
        log->info("      --{}{} : {}", std::string(sub->name()),
                  sub->is_repeated() ? " (repeatable)" : "", type);
        if (sub->json_name() != sub->name()) {
          log->info("          alias: --{}", std::string(sub->json_name()));
        }
      }
    }

    /// Print fields of a protobuf oneof (e.g. Command.command or
    /// Query.Payload.query).
    void printOneofFields(logger::LoggerPtr log,
                          const google::protobuf::Descriptor *descriptor,
                          const std::string &oneof_name) {
      const auto *oneof = descriptor->FindOneofByName(oneof_name);
      if (oneof == nullptr) {
        log->error("oneof '{}' not found in {}", oneof_name,
                   std::string(descriptor->full_name()));
        return;
      }
      for (int i = 0; i < oneof->field_count(); ++i) {
        printOneofMember(log, oneof->field(i));
      }
    }

    /// Ensure a rapidjson object has the members required by
    /// JsonQueryFactory::deserialize, filling defaults when absent.
    void ensureQueryMetaFields(Document &doc,
                               const std::string &creator_account_id) {
      auto &allocator = doc.GetAllocator();
      if (not doc.HasMember("created_ts") or
          not doc["created_ts"].IsUint64()) {
        doc.AddMember("created_ts",
                      static_cast<uint64_t>(iroha::time::now()),
                      allocator);
      }
      if (not doc.HasMember("creator_account_id") or
          not doc["creator_account_id"].IsString()) {
        doc.AddMember("creator_account_id",
                      rapidjson::Value(creator_account_id.c_str(),
                                       allocator),
                      allocator);
      }
      if (not doc.HasMember("query_counter") or
          not doc["query_counter"].IsUint64()) {
        doc.AddMember("query_counter", static_cast<uint64_t>(1), allocator);
      }
      if (not doc.HasMember("signature") or
          not doc["signature"].IsObject()) {
        rapidjson::Value signature(rapidjson::kObjectType);
        // hexstringToArray needs valid hex of the right size;
        // the signature is cleared and re-signed before sending anyway.
        signature.AddMember(
            "pubkey",
            rapidjson::Value(
                "000000000000000000000000000000000000000000000000000000000000"
                "0000",
                allocator),
            allocator);
        signature.AddMember(
            "signature",
            rapidjson::Value(
                "000000000000000000000000000000000000000000000000000000000000"
                "000000000000000000000000000000000000000000000000000000000000"
                "00000000",
                allocator),
            allocator);
        doc.AddMember("signature", signature, allocator);
      }
    }

    /// Fill in missing meta fields of a protocol::Query.
    void ensureProtoQueryMeta(iroha::protocol::Query &query,
                              const std::string &creator_account_id) {
      auto *meta = query.mutable_payload()->mutable_meta();
      if (meta->created_time() == 0) {
        meta->set_created_time(iroha::time::now());
      }
      if (meta->creator_account_id().empty()) {
        meta->set_creator_account_id(creator_account_id);
      }
      if (meta->query_counter() == 0) {
        meta->set_query_counter(1);
      }
      query.clear_signature();
    }

  }  // namespace

  iroha::expected::Result<std::vector<iroha::protocol::Command>,
                          std::string>
  commandsFromJson(const std::string &json, logger::LoggerPtr log) {
    auto doc = iroha::model::converters::stringToJson(json);
    if (not doc or not doc->IsArray()) {
      return iroha::expected::makeError(
          "commands must be a JSON array of command objects");
    }

    iroha::model::converters::JsonCommandFactory json_factory;
    iroha::model::converters::PbCommandFactory pb_factory;

    std::vector<iroha::protocol::Command> commands;
    commands.reserve(doc->Size());
    size_t index = 0;
    for (const auto &element : doc->GetArray()) {
      ++index;
      if (not element.IsObject()) {
        return iroha::expected::makeError(
            "command #" + std::to_string(index) + " is not a JSON object");
      }

      iroha::protocol::Command proto_command;
      if (element.HasMember("command_type")) {
        // interactive-CLI "save" format
        auto model_command =
            json_factory.deserializeAbstractCommand(element);
        if (not model_command) {
          return iroha::expected::makeError(
              "cannot parse command #" + std::to_string(index) +
              " (command_type format)");
        }
        proto_command =
            pb_factory.serializeAbstractCommand(**model_command);
      } else {
        // protobuf JSON mapping, e.g. {"createAccount": {...}}
        auto status = google::protobuf::util::JsonStringToMessage(
            stringifyJson(element), &proto_command);
        if (not status.ok()) {
          return iroha::expected::makeError(
              "cannot parse command #" + std::to_string(index) + ": " +
              std::string(status.message()));
        }
      }

      if (proto_command.command_case() ==
          iroha::protocol::Command::COMMAND_NOT_SET) {
        return iroha::expected::makeError(
            "command #" + std::to_string(index) +
            " does not contain any known command");
      }
      commands.push_back(std::move(proto_command));
    }

    if (commands.empty()) {
      return iroha::expected::makeError("commands array is empty");
    }
    return iroha::expected::makeValue(std::move(commands));
  }

  iroha::expected::Result<iroha::protocol::Query, std::string> queryFromJson(
      const std::string &json,
      const std::string &creator_account_id,
      logger::LoggerPtr log) {
    auto doc = iroha::model::converters::stringToJson(json);
    if (not doc or not doc->IsObject()) {
      return iroha::expected::makeError("query must be a JSON object");
    }

    iroha::protocol::Query query;
    if (doc->HasMember("query_type")) {
      // interactive-CLI "save" format
      ensureQueryMetaFields(*doc, creator_account_id);
      iroha::model::converters::JsonQueryFactory json_factory(log);
      auto model_query =
          json_factory.deserialize(stringifyJson(*doc));
      if (not model_query) {
        return iroha::expected::makeError(
            "cannot parse query (query_type format)");
      }
      auto serialized = iroha::model::converters::PbQueryFactory(log)
                            .serialize(*model_query);
      if (not serialized) {
        return iroha::expected::makeError(
            "cannot serialize query to protobuf format");
      }
      query = std::move(serialized.value());
      ensureProtoQueryMeta(query, creator_account_id);
    } else {
      // protobuf JSON mapping of Query::Payload,
      // e.g. {"getAccount": {"accountId": "..."}}
      iroha::protocol::Query_Payload payload;
      auto status = google::protobuf::util::JsonStringToMessage(
          stringifyJson(*doc), &payload);
      if (not status.ok()) {
        return iroha::expected::makeError(
            "cannot parse query: " + std::string(status.message()));
      }
      query.mutable_payload()->CopyFrom(payload);
      ensureProtoQueryMeta(query, creator_account_id);
    }

    if (query.payload().query_case() ==
        iroha::protocol::Query_Payload::QUERY_NOT_SET) {
      return iroha::expected::makeError(
          "query does not contain any known query type");
    }
    return iroha::expected::makeValue(std::move(query));
  }

  iroha::expected::Result<iroha::protocol::Query, std::string>
  queryFromPayload(iroha::protocol::Query_Payload payload,
                   const std::string &creator_account_id) {
    if (payload.query_case() ==
        iroha::protocol::Query_Payload::QUERY_NOT_SET) {
      return iroha::expected::makeError(
          "query does not contain any known query type");
    }
    iroha::protocol::Query query;
    query.mutable_payload()->CopyFrom(std::move(payload));
    ensureProtoQueryMeta(query, creator_account_id);
    return iroha::expected::makeValue(std::move(query));
  }

  void printCommandHelp(logger::LoggerPtr log) {
    log->info("Transaction commands accepted by -commands or as flags.");
    log->info("");
    log->info("Flag form: --<command> --<field_name>=<value> ...");
    log->info("  e.g. --transferAsset --src_account_id=admin@test"
              " --dest_account_id=user@test --asset_id=coin#test"
              " --amount=100");
    log->info("Global flags (--account_name, --key_path, ...) must come"
              " before command flags.");
    log->info("");
    log->info("JSON form: pass a JSON array; each element may use either"
              " format:");
    log->info("  - protobuf JSON mapping (field names below)");
    log->info("  - interactive save format ({{\"command_type\": ...}})");
    log->info("");
    printOneofFields(log, iroha::protocol::Command::descriptor(), "command");

    // Also list the command_type names of the save format.
    iroha::model::converters::JsonCommandFactory json_factory;
    const auto types = json_factory.commandTypes();
    if (not types.empty()) {
      log->info("");
      log->info("Save-format command_type values:");
      for (const auto &type : types) {
        log->info("  {}", type);
      }
    }
  }

  void printQueryHelp(logger::LoggerPtr log) {
    log->info("Queries accepted by -query or as flags.");
    log->info("");
    log->info("Flag form: --<query> --<field_name>=<value> ...");
    log->info("  e.g. --getAccount --account_id=admin@test");
    log->info("Global flags (--account_name, --key_path, ...) must come"
              " before query flags.");
    log->info("");
    log->info("JSON form: the JSON object may use either format:");
    log->info("  - protobuf JSON mapping of Query::Payload (fields below)");
    log->info("  - interactive save format ({{\"query_type\": ...}})");
    log->info("");
    printOneofFields(log,
                     iroha::protocol::Query_Payload::descriptor(),
                     "query");

    iroha::model::converters::JsonQueryFactory json_factory(log);
    const auto types = json_factory.queryTypes();
    if (not types.empty()) {
      log->info("");
      log->info("Save-format query_type values:");
      for (const auto &type : types) {
        log->info("  {}", type);
      }
    }
  }

}  // namespace iroha_cli
