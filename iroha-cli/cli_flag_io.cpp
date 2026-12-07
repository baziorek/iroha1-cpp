/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cli_flag_io.hpp"

#include <cctype>
#include <charconv>
#include <cstdlib>
#include <optional>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/util/json_util.h>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include "model/converters/json_common.hpp"

namespace iroha_cli {

  namespace {

    using rapidjson::Document;
    using rapidjson::Value;

    enum class InvocationKind { kCommand, kQuery };

    struct InvocationInfo {
      InvocationKind kind;
      /// canonical protobuf oneof member name (snake_case)
      std::string name;
    };

    /// alias (proto name or json_name) -> canonical field name,
    /// collected for every field of every command/query member message.
    struct NameTables {
      /// invocation flag alias -> info
      std::map<std::string, InvocationInfo> invocations;
      /// field flag alias -> canonical protobuf field name
      std::map<std::string, std::string> field_aliases;
    };

    void collectMessageFields(const google::protobuf::Descriptor *message,
                              NameTables &tables) {
      for (int i = 0; i < message->field_count(); ++i) {
        const auto *field = message->field(i);
        tables.field_aliases[std::string(field->name())] = std::string(field->name());
        tables.field_aliases[std::string(field->json_name())] = std::string(field->name());
      }
    }

    NameTables buildNameTables() {
      NameTables tables;
      const auto *command_desc =
          iroha::protocol::Command::descriptor();
      const auto *command_oneof =
          command_desc->FindOneofByName("command");
      for (int i = 0; i < command_oneof->field_count(); ++i) {
        const auto *member = command_oneof->field(i);
        tables.invocations[std::string(member->name())] =
            {InvocationKind::kCommand, std::string(member->name())};
        tables.invocations[std::string(member->json_name())] =
            {InvocationKind::kCommand, std::string(member->name())};
        collectMessageFields(member->message_type(), tables);
      }
      const auto *payload_desc =
          iroha::protocol::Query_Payload::descriptor();
      const auto *query_oneof = payload_desc->FindOneofByName("query");
      for (int i = 0; i < query_oneof->field_count(); ++i) {
        const auto *member = query_oneof->field(i);
        tables.invocations[std::string(member->name())] =
            {InvocationKind::kQuery, std::string(member->name())};
        tables.invocations[std::string(member->json_name())] =
            {InvocationKind::kQuery, std::string(member->name())};
        collectMessageFields(member->message_type(), tables);
      }
      return tables;
    }

    /// Split "--name=value" / "--name" into name and optional inline value.
    std::pair<std::string, std::optional<std::string>> splitFlag(
        const std::string &token) {
      auto eq = token.find('=');
      if (eq == std::string::npos) {
        return {token.substr(2), std::nullopt};
      }
      return {token.substr(2, eq - 2), token.substr(eq + 1)};
    }

    bool looksLikeInteger(const std::string &value) {
      if (value.empty()) {
        return false;
      }
      size_t pos = (value[0] == '-' or value[0] == '+') ? 1 : 0;
      if (pos == value.size()) {
        return false;
      }
      for (size_t i = pos; i < value.size(); ++i) {
        if (not std::isdigit(static_cast<unsigned char>(value[i]))) {
          return false;
        }
      }
      return true;
    }

    bool looksLikeNumber(const std::string &value) {
      if (looksLikeInteger(value)) {
        return true;
      }
      char *end = nullptr;
      std::strtod(value.c_str(), &end);
      return end != value.c_str() and *end == '\0';
    }

    /**
     * Convert a raw flag value to a rapidjson Value matching the
     * protobuf field type. Returns false on error.
     */
    bool flagValueToJson(
        const google::protobuf::FieldDescriptor *field,
        const std::string &raw,
        Document::AllocatorType &allocator,
        Value &out,
        std::string &error) {
      using google::protobuf::FieldDescriptor;
      switch (field->type()) {
        case FieldDescriptor::TYPE_MESSAGE: {
          // message-typed fields take an inline JSON object
          auto parsed =
              iroha::model::converters::stringToJson(raw);
          if (not parsed) {
            error = std::string("field --") + std::string(field->name())
                    + ": value is not valid JSON";
            return false;
          }
          out.CopyFrom(*parsed, allocator);
          return true;
        }
        case FieldDescriptor::TYPE_ENUM:
          if (looksLikeInteger(raw)) {
            out.SetInt64(std::stoll(raw));
          } else {
            out.SetString(raw.c_str(), allocator);
          }
          return true;
        case FieldDescriptor::TYPE_BOOL:
          if (raw == "true" or raw == "false") {
            out.SetBool(raw == "true");
          } else {
            out.SetString(raw.c_str(), allocator);
          }
          return true;
        case FieldDescriptor::TYPE_INT32:
        case FieldDescriptor::TYPE_SINT32:
        case FieldDescriptor::TYPE_SFIXED32:
        case FieldDescriptor::TYPE_INT64:
        case FieldDescriptor::TYPE_SINT64:
        case FieldDescriptor::TYPE_SFIXED64:
          if (looksLikeInteger(raw)) {
            out.SetInt64(std::stoll(raw));
          } else {
            out.SetString(raw.c_str(), allocator);
          }
          return true;
        case FieldDescriptor::TYPE_UINT32:
        case FieldDescriptor::TYPE_FIXED32:
        case FieldDescriptor::TYPE_UINT64:
        case FieldDescriptor::TYPE_FIXED64:
          if (looksLikeInteger(raw)) {
            out.SetUint64(std::stoull(raw));
          } else {
            out.SetString(raw.c_str(), allocator);
          }
          return true;
        case FieldDescriptor::TYPE_FLOAT:
        case FieldDescriptor::TYPE_DOUBLE:
          if (looksLikeNumber(raw)) {
            out.SetDouble(std::strtod(raw.c_str(), nullptr));
          } else {
            out.SetString(raw.c_str(), allocator);
          }
          return true;
        default:
          // TYPE_STRING, TYPE_BYTES
          out.SetString(raw.c_str(), allocator);
          return true;
      }
    }

    std::string stringify(const Value &value) {
      rapidjson::StringBuffer buffer;
      rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
      value.Accept(writer);
      return buffer.GetString();
    }

    /**
     * Build a JSON object for one invocation: {"<oneof_member_name>":
     * {<field>: <value>, ...}} using protobuf field names.
     */
    boost::optional<std::string> invocationToJson(
        const google::protobuf::FieldDescriptor *oneof_member,
        const FlagFieldValues &field_values,
        std::string &error) {
      const auto *message = oneof_member->message_type();
      Document doc;
      doc.SetObject();
      auto &allocator = doc.GetAllocator();

      for (int i = 0; i < message->field_count(); ++i) {
        const auto *field = message->field(i);
        auto it = field_values.find(std::string(field->name()));
        if (it == field_values.end() or it->second.empty()) {
          continue;
        }
        if (field->is_repeated()) {
          Value array(rapidjson::kArrayType);
          for (const auto &raw : it->second) {
            Value v;
            if (not flagValueToJson(field, raw, allocator, v, error)) {
              return boost::none;
            }
            array.PushBack(v, allocator);
          }
          Value name(std::string(field->name()).c_str(), allocator);
          doc.AddMember(name, array, allocator);
        } else {
          // last occurrence wins for scalar fields
          Value v;
          if (not flagValueToJson(field, it->second.back(), allocator, v,
                                  error)) {
            return boost::none;
          }
          Value name(std::string(field->name()).c_str(), allocator);
          doc.AddMember(name, v, allocator);
        }
      }

      Document wrapper;
      wrapper.SetObject();
      Value payload;
      payload.CopyFrom(doc, wrapper.GetAllocator());
      Value member_name(
          std::string(oneof_member->name()).c_str(),
          wrapper.GetAllocator());
      wrapper.AddMember(member_name, payload, wrapper.GetAllocator());
      return stringify(wrapper);
    }

    /// Find a oneof member field descriptor by canonical name.
    const google::protobuf::FieldDescriptor *findOneofMember(
        const google::protobuf::Descriptor *oneof_owner,
        const std::string &oneof_name,
        const std::string &member_name) {
      const auto *oneof = oneof_owner->FindOneofByName(oneof_name);
      for (int i = 0; i < oneof->field_count(); ++i) {
        if (oneof->field(i)->name() == member_name) {
          return oneof->field(i);
        }
      }
      return nullptr;
    }

  }  // namespace

  iroha::expected::Result<FlagExtraction, std::string>
  extractCommandLineFlags(int &argc, char **argv, logger::LoggerPtr log) {
    static const NameTables tables = buildNameTables();

    FlagExtraction result;
    std::vector<char *> kept;
    kept.reserve(argc);
    kept.push_back(argv[0]);

    bool seen_invocation = false;
    for (int i = 1; i < argc; ++i) {
      std::string token = argv[i];
      if (token.rfind("--", 0) != 0 or token.size() <= 2) {
        kept.push_back(argv[i]);
        continue;
      }

      auto [flag_name, inline_value] = splitFlag(token);
      auto inv_it = tables.invocations.find(flag_name);
      if (inv_it != tables.invocations.end()) {
        if (inline_value.has_value()) {
          return iroha::expected::makeError(
              std::string("--") + flag_name
              + " does not take a value; pass its fields as separate "
                "--<field_name>=<value> flags");
        }
        const bool is_query =
            inv_it->second.kind == InvocationKind::kQuery;
        for (const auto &inv : result.invocations) {
          if (inv.name == inv_it->second.name
              and inv.is_query == is_query) {
            return iroha::expected::makeError(
                std::string("duplicate flag --") + flag_name);
          }
        }
        result.invocations.push_back(
            {inv_it->second.name, flag_name, is_query});
        seen_invocation = true;
        continue;
      }

      if (seen_invocation) {
        auto field_it = tables.field_aliases.find(flag_name);
        if (field_it != tables.field_aliases.end()) {
          std::string value;
          if (inline_value.has_value()) {
            value = *inline_value;
          } else {
            if (i + 1 >= argc) {
              return iroha::expected::makeError(
                  std::string("flag --") + flag_name
                  + " requires a value");
            }
            value = argv[++i];
          }
          result.field_values[field_it->second].push_back(value);
          continue;
        }
      }

      kept.push_back(argv[i]);
    }

    // compact argv in place for gflags
    for (size_t i = 0; i < kept.size(); ++i) {
      argv[i] = kept[i];
    }
    argv[kept.size()] = nullptr;
    argc = static_cast<int>(kept.size());
    return iroha::expected::makeValue(std::move(result));
  }

  namespace {

  }  // namespace

  iroha::expected::Result<std::vector<iroha::protocol::Command>,
                          std::string>
  commandsFromFlags(const FlagExtraction &extraction,
                    logger::LoggerPtr log) {
    std::vector<iroha::protocol::Command> commands;
    for (const auto &inv : extraction.invocations) {
      if (inv.is_query) {
        continue;
      }
      auto *member = findOneofMember(
          iroha::protocol::Command::descriptor(), "command", inv.name);
      if (member == nullptr) {
        return iroha::expected::makeError(
            "unknown command flag: " + inv.name);
      }
      std::string error;
      auto json = invocationToJson(member, extraction.field_values,
                                   error);
      if (not json) {
        return iroha::expected::makeError(error);
      }
      iroha::protocol::Command command;
      auto status = google::protobuf::util::JsonStringToMessage(
          *json, &command);
      if (not status.ok() or
          command.command_case() ==
              iroha::protocol::Command::COMMAND_NOT_SET) {
        return iroha::expected::makeError(
            "cannot build command --" + inv.json_name + ": "
            + (error.empty() ? std::string(status.message()) : error));
      }
      commands.push_back(std::move(command));
    }
    if (commands.empty()) {
      return iroha::expected::makeError(
          "no transaction command flags given");
    }
    return iroha::expected::makeValue(std::move(commands));
  }

  iroha::expected::Result<iroha::protocol::Query_Payload, std::string>
  queryPayloadFromFlags(const FlagExtraction &extraction,
                        logger::LoggerPtr log) {
    std::vector<const FlagInvocation *> queries;
    for (const auto &inv : extraction.invocations) {
      if (inv.is_query) {
        queries.push_back(&inv);
      }
    }
    if (queries.empty()) {
      return iroha::expected::makeError("no query flag given");
    }
    if (queries.size() > 1) {
      return iroha::expected::makeError(
          "only one query flag may be given per invocation");
    }
    const auto &inv = *queries.front();
    auto *member = findOneofMember(
        iroha::protocol::Query_Payload::descriptor(), "query", inv.name);
    if (member == nullptr) {
      return iroha::expected::makeError(
          "unknown query flag: " + inv.name);
    }
    std::string error;
    auto json = invocationToJson(member, extraction.field_values, error);
    if (not json) {
      return iroha::expected::makeError(error);
    }
    iroha::protocol::Query_Payload payload;
    auto status = google::protobuf::util::JsonStringToMessage(
        *json, &payload);
    if (not status.ok() or
        payload.query_case() ==
            iroha::protocol::Query_Payload::QUERY_NOT_SET) {
      return iroha::expected::makeError(
          "cannot build query --" + inv.json_name + ": "
          + (error.empty() ? std::string(status.message()) : error));
    }
    return iroha::expected::makeValue(std::move(payload));
  }

}  // namespace iroha_cli
