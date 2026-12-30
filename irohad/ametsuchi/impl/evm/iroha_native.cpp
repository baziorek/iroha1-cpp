/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/impl/evm/iroha_native.hpp"

#include <chrono>
#include <cctype>
#include <cstdio>
#include <functional>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>
#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>
#include <google/protobuf/util/json_util.h>
#include <google/protobuf/timestamp.pb.h>

#include "ametsuchi/command_executor.hpp"
#include "ametsuchi/specific_query_executor.hpp"
#include "backend/protobuf/commands/proto_command.hpp"
#include "backend/protobuf/queries/proto_query.hpp"
#include "backend/protobuf/query_responses/proto_query_response.hpp"
#include "commands.pb.h"
#include "common/result.hpp"
#include "common/std_format.hpp"
#include "common/visitor.hpp"
#include "queries.pb.h"
#include "validators/field_validator.hpp"
#include "validators/protobuf/proto_command_validator.hpp"
#include "validators/protobuf/proto_query_validator.hpp"
#include "validators/query_validator.hpp"
#include "validators/transaction_validator.hpp"
#include "validators/validators_common.hpp"

#include "ametsuchi/impl/evm/evm_abi.hpp"

namespace iroha::ametsuchi::evm {
namespace {

  using Json = nlohmann::json;

  // ------------------------------------------------------------------
  // Command / query plumbing (mirrors the Go FFI wrappers)
  // ------------------------------------------------------------------

  expected::Result<void, std::string> executeCommand(
      const NativeContext &ctx, iroha::protocol::Command &command) {
    using namespace iroha::expected;

    if (auto maybe_error =
            shared_model::validation::ProtoCommandValidator().validate(
                command)) {
      return makeError(maybe_error.value().toString());
    }

    shared_model::proto::Command proto_command(command);

    if (auto maybe_error =
            iroha::visit(
                shared_model::validation::CommandValidatorVisitor<
                    shared_model::validation::FieldValidator>{
                    std::make_shared<
                        shared_model::validation::ValidatorsConfig>(0)},
                proto_command.get())) {
      return makeError(maybe_error.value().toString());
    }

    return ctx.command_executor
        .execute(proto_command,
                 ctx.caller_account_id,
                 std::string{},
                 0,
                 true)
        .match([](const auto &) -> expected::Result<void, std::string> {
                return makeValue();
              },
              [](const auto &error) -> expected::Result<void, std::string> {
                return makeError(std::format(
                    "Error executing {} command: {}",
                    error.error.command_name,
                    error.error.error_extra));
              });
  }

  void setQueryMeta(iroha::protocol::Query &query,
                    const NativeContext &ctx) {
    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
    auto *meta = query.mutable_payload()->mutable_meta();
    meta->set_created_time(static_cast<uint64_t>(now_ms));
    meta->set_creator_account_id(ctx.caller_account_id);
    meta->set_query_counter(1);
  }

  expected::Result<iroha::protocol::QueryResponse, std::string>
  executeQuery(const NativeContext &ctx, iroha::protocol::Query &query) {
    using namespace iroha::expected;

    if (auto maybe_error =
            shared_model::validation::ProtoQueryValidator().validate(query)) {
      return makeError(maybe_error.value().toString());
    }

    shared_model::proto::Query proto_query(query);

    if (auto maybe_error =
            shared_model::validation::QueryValidator<
                shared_model::validation::FieldValidator,
                shared_model::validation::QueryValidatorVisitor<
                    shared_model::validation::FieldValidator>>(
                std::make_shared<
                    shared_model::validation::ValidatorsConfig>(0))
                .validate(proto_query)) {
      return makeError(maybe_error.value().toString());
    }

    auto response = ctx.query_executor.execute(proto_query);
    auto &proto_response =
        static_cast<shared_model::proto::QueryResponse *>(response.get())
            ->getTransport();

    if (proto_response.has_error_response()) {
      const auto &err = proto_response.error_response();
      return makeError(std::format("Query error {}: {}",
                                   err.error_code(),
                                   err.message()));
    }
    return makeValue(proto_response);
  }

  // ------------------------------------------------------------------
  // Small conversion helpers
  // ------------------------------------------------------------------

  // ------------------------------------------------------------------
  // JSON serialisation compatible with the Go `encoding/json` output
  // produced by the Burrow implementation: proto field names are emitted
  // as-is (snake_case, matching the generated Go struct tags), unpopulated
  // fields are omitted, and oneof members are wrapped in an object keyed
  // by the PascalCase oneof name containing a single PascalCase field.
  // ------------------------------------------------------------------

  void appendGoJsonMessage(std::string &out,
                           const google::protobuf::Message &msg);

  std::string goJsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (const unsigned char c : s) {
      switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '<': out += "\\u003c"; break;
        case '>': out += "\\u003e"; break;
        case '&': out += "\\u0026"; break;
        default:
          if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
          } else {
            out.push_back(static_cast<char>(c));
          }
      }
    }
    out.push_back('"');
    return out;
  }

  std::string pascalCase(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    bool capitalize = true;
    for (const char c : name) {
      if (c == '_') {
        capitalize = true;
      } else if (capitalize) {
        out.push_back(static_cast<char>(
            std::toupper(static_cast<unsigned char>(c))));
        capitalize = false;
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  std::string base64Encode(std::string_view data) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
      const uint32_t b0 = static_cast<uint8_t>(data[i]);
      const uint32_t b1 =
          i + 1 < data.size() ? static_cast<uint8_t>(data[i + 1]) : 0;
      const uint32_t b2 =
          i + 2 < data.size() ? static_cast<uint8_t>(data[i + 2]) : 0;
      const uint32_t n = (b0 << 16) | (b1 << 8) | b2;
      out.push_back(kAlphabet[(n >> 18) & 63]);
      out.push_back(kAlphabet[(n >> 12) & 63]);
      out.push_back(i + 1 < data.size() ? kAlphabet[(n >> 6) & 63] : '=');
      out.push_back(i + 2 < data.size() ? kAlphabet[n & 63] : '=');
    }
    return out;
  }

  /// Serialize a single (non-map) field value. `index` is -1 for a
  /// singular field or the element position for a repeated field.
  void appendGoJsonScalar(std::string &out,
                          const google::protobuf::FieldDescriptor *field,
                          const google::protobuf::Reflection *ref,
                          const google::protobuf::Message &msg,
                          int index) {
    using google::protobuf::FieldDescriptor;
    const bool rep = index >= 0;
    switch (field->cpp_type()) {
      case FieldDescriptor::CPPTYPE_INT32:
        out += std::to_string(rep ? ref->GetRepeatedInt32(msg, field, index)
                                  : ref->GetInt32(msg, field));
        break;
      case FieldDescriptor::CPPTYPE_INT64:
        out += std::to_string(rep ? ref->GetRepeatedInt64(msg, field, index)
                                  : ref->GetInt64(msg, field));
        break;
      case FieldDescriptor::CPPTYPE_UINT32:
        out += std::to_string(rep ? ref->GetRepeatedUInt32(msg, field, index)
                                  : ref->GetUInt32(msg, field));
        break;
      case FieldDescriptor::CPPTYPE_UINT64:
        out += std::to_string(rep ? ref->GetRepeatedUInt64(msg, field, index)
                                  : ref->GetUInt64(msg, field));
        break;
      case FieldDescriptor::CPPTYPE_DOUBLE:
        out += std::to_string(rep ? ref->GetRepeatedDouble(msg, field, index)
                                  : ref->GetDouble(msg, field));
        break;
      case FieldDescriptor::CPPTYPE_FLOAT:
        out += std::to_string(rep ? ref->GetRepeatedFloat(msg, field, index)
                                  : ref->GetFloat(msg, field));
        break;
      case FieldDescriptor::CPPTYPE_BOOL:
        out += (rep ? ref->GetRepeatedBool(msg, field, index)
                    : ref->GetBool(msg, field))
                   ? "true"
                   : "false";
        break;
      case FieldDescriptor::CPPTYPE_ENUM:
        out += std::to_string(rep ? ref->GetRepeatedEnumValue(msg, field,
                                                             index)
                                  : ref->GetEnumValue(msg, field));
        break;
      case FieldDescriptor::CPPTYPE_STRING: {
        const auto v = rep ? ref->GetRepeatedString(msg, field, index)
                           : ref->GetString(msg, field);
        if (field->type() == FieldDescriptor::TYPE_BYTES) {
          out += goJsonEscape(base64Encode(v));
        } else {
          out += goJsonEscape(v);
        }
        break;
      }
      case FieldDescriptor::CPPTYPE_MESSAGE: {
        const auto &sub = rep
                              ? ref->GetRepeatedMessage(msg, field, index)
                              : ref->GetMessage(msg, field);
        appendGoJsonMessage(out, sub);
        break;
      }
    }
  }

  /// Serialize one field (name + value) of `msg`.
  void appendGoJsonField(std::string &out,
                         const google::protobuf::FieldDescriptor *field,
                         const google::protobuf::Reflection *ref,
                         const google::protobuf::Message &msg) {
    using google::protobuf::FieldDescriptor;
    const auto append_value = [&](std::string &dst, int index) {
      appendGoJsonScalar(dst, field, ref, msg, index);
    };

    if (field->is_map()) {
      // No Iroha proto uses map fields; emit an empty object for
      // completeness.
      out += goJsonEscape(field->name());
      out += ":{}";
      return;
    }

    if (field->is_repeated()) {
      out += goJsonEscape(field->name());
      out += ":[";
      const int size = ref->FieldSize(msg, field);
      for (int i = 0; i < size; ++i) {
        if (i) {
          out += ",";
        }
        append_value(out, i);
      }
      out += "]";
      return;
    }

    out += goJsonEscape(field->name());
    out += ":";
    append_value(out, -1);
  }

  void appendGoJsonMessage(std::string &out,
                           const google::protobuf::Message &msg) {
    out += "{";
    const auto *ref = msg.GetReflection();
    std::vector<const google::protobuf::FieldDescriptor *> fields;
    ref->ListFields(msg, &fields);
    bool first = true;
    for (const auto *field : fields) {
      if (!first) {
        out += ",";
      }
      first = false;
      const auto *oneof = field->real_containing_oneof();
      if (oneof) {
        out += goJsonEscape(pascalCase(oneof->name()));
        out += ":{";
        out += goJsonEscape(pascalCase(field->name()));
        out += ":";
        appendGoJsonScalar(out, field, ref, msg, -1);
        out += "}";
      } else {
        appendGoJsonField(out, field, ref, msg);
      }
    }
    out += "}";
  }

  std::string messageToJson(const google::protobuf::Message &message) {
    std::string out;
    appendGoJsonMessage(out, message);
    return out;
  }

  template <typename Range>
  std::string repeatedMessagesToJson(const Range &messages) {
    std::string out = "[";
    bool first = true;
    for (const auto &m : messages) {
      if (!first) {
        out += ",";
      }
      first = false;
      out += messageToJson(m);
    }
    out += "]";
    return out;
  }

  /// Scalar arguments (amounts, numbers, booleans, enum names) cannot
  /// legitimately contain NUL bytes. The Go implementation passed them
  /// through a NUL-terminated C FFI boundary, so embedded NULs were
  /// silently dropped; truncate at the first NUL to preserve that
  /// behaviour for scalar fields while identifier/text fields keep
  /// their declared length.
  std::string_view scalarArg(std::string_view s) {
    if (const auto nul = s.find('\0'); nul != std::string_view::npos) {
      s = s.substr(0, nul);
    }
    return s;
  }

  expected::Result<uint64_t, std::string> parseUint(std::string_view s,
                                                    std::string_view what) {
    s = scalarArg(s);
    if (s.empty()) {
      return iroha::expected::makeError(
          std::format("{}: empty value", what));
    }
    uint64_t value = 0;
    for (char c : s) {
      if (c < '0' || c > '9') {
        return iroha::expected::makeError(
            std::format("{}: invalid number '{}'", what, s));
      }
      value = value * 10 + static_cast<uint64_t>(c - '0');
    }
    return iroha::expected::makeValue(value);
  }

  expected::Result<bool, std::string> parseBool(std::string_view s) {
    s = scalarArg(s);
    if (s == "true" || s == "1" || s == "t" || s == "T" || s == "TRUE" ||
        s == "True") {
      return iroha::expected::makeValue(true);
    }
    if (s == "false" || s == "0" || s == "f" || s == "F" || s == "FALSE" ||
        s == "False") {
      return iroha::expected::makeValue(false);
    }
    return iroha::expected::makeError(
        std::format("invalid boolean value '{}'", s));
  }

  /// Build TxPaginationMeta from the string arguments used by the Go
  /// implementation. `first_tx_hash` is intentionally ignored — the Go
  /// code never mapped it into the proto message (parity with upstream).
  void fillPaginationMeta(iroha::protocol::TxPaginationMeta *meta,
                          std::string_view page_size,
                          std::string_view first_tx_time,
                          std::string_view last_tx_time,
                          std::string_view first_tx_height,
                          std::string_view last_tx_height,
                          std::string_view ordering) {
    auto size_res = parseUint(page_size, "page_size");
    if (size_res.has_value()) {
      meta->set_page_size(static_cast<uint32_t>(size_res.value()));
    }

    auto fill_time = [](std::string_view ms_str,
                        google::protobuf::Timestamp *ts) -> bool {
      auto ms_res = parseUint(ms_str, "tx_time");
      if (!ms_res.has_value() || ms_str.empty()) {
        return false;
      }
      const uint64_t ms = ms_res.value();
      ts->set_seconds(static_cast<int64_t>(ms / 1000));
      ts->set_nanos(static_cast<int32_t>((ms % 1000) * 1000000));
      return true;
    };

    if (!first_tx_time.empty()) {
      google::protobuf::Timestamp ts;
      if (fill_time(first_tx_time, &ts)) {
        *meta->mutable_first_tx_time() = ts;
      }
    }
    if (!last_tx_time.empty()) {
      google::protobuf::Timestamp ts;
      if (fill_time(last_tx_time, &ts)) {
        *meta->mutable_last_tx_time() = ts;
      }
    }
    if (!first_tx_height.empty()) {
      if (auto h = parseUint(first_tx_height, "first_tx_height");
          h.has_value()) {
        meta->set_first_tx_height(h.value());
      }
    }
    if (!last_tx_height.empty()) {
      if (auto h = parseUint(last_tx_height, "last_tx_height");
          h.has_value()) {
        meta->set_last_tx_height(h.value());
      }
    }
    if (!ordering.empty()) {
      try {
        auto parsed = Json::parse(ordering);
        if (parsed.is_array()) {
          auto *ord = meta->mutable_ordering();
          for (const auto &item : parsed) {
            auto *fo = ord->add_sequence();
            const std::string field =
                item.value("field", std::string{});
            const std::string direction =
                item.value("direction", std::string{});
            for (int v = 0; v <= 1; ++v) {
              if (field ==
                  iroha::protocol::Field_Name(
                      static_cast<iroha::protocol::Field>(v))) {
                fo->set_field(static_cast<iroha::protocol::Field>(v));
                break;
              }
            }
            for (int v = 0; v <= 1; ++v) {
              if (direction ==
                  iroha::protocol::Direction_Name(
                      static_cast<iroha::protocol::Direction>(v))) {
                fo->set_direction(
                    static_cast<iroha::protocol::Direction>(v));
                break;
              }
            }
          }
        }
      } catch (const Json::exception &) {
        // ignore malformed ordering, same leniency as the Go side
      }
    }
  }

  // ------------------------------------------------------------------
  // Result helpers
  // ------------------------------------------------------------------

  using HandlerResult = expected::Result<std::string, std::string>;
  using Handler = std::function<HandlerResult(
      const NativeContext &, std::string_view)>;

  HandlerResult decodeArgsOrError(std::string_view input,
                                  size_t count,
                                  std::vector<std::string> &args) {
    auto res = decodeStringArgs(input, count);
    if (!res.has_value()) {
      return iroha::expected::makeError(res.error());
    }
    args = res.value();
    return iroha::expected::makeValue(std::string{});
  }

  HandlerResult boolResult(bool ok) {
    return iroha::expected::makeValue(encodeBoolReturn(ok));
  }

  HandlerResult stringResult(std::string_view s) {
    return iroha::expected::makeValue(encodeStringReturn(s));
  }

  // ------------------------------------------------------------------
  // Command handlers (all return bool)
  // ------------------------------------------------------------------

  HandlerResult h_transferAsset(const NativeContext &ctx,
                                std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 5, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_transfer_asset();
    m->set_src_account_id(a[0]);
    m->set_dest_account_id(a[1]);
    m->set_asset_id(a[2]);
    m->set_description(a[3]);
    m->set_amount(std::string(scalarArg(a[4])));
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_createAccount(const NativeContext &ctx,
                                std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 3, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_create_account();
    m->set_account_name(a[0]);
    m->set_domain_id(a[1]);
    m->set_public_key(a[2]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_addAssetQuantity(const NativeContext &ctx,
                                   std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_add_asset_quantity();
    m->set_asset_id(a[0]);
    m->set_amount(std::string(scalarArg(a[1])));
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_subtractAssetQuantity(const NativeContext &ctx,
                                        std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_subtract_asset_quantity();
    m->set_asset_id(a[0]);
    m->set_amount(std::string(scalarArg(a[1])));
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_setAccountDetail(const NativeContext &ctx,
                                   std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 3, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_set_account_detail();
    m->set_account_id(a[0]);
    m->set_key(a[1]);
    m->set_value(a[2]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_setAccountQuorum(const NativeContext &ctx,
                                   std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    auto quorum = parseUint(a[1], "quorum");
    if (!quorum.has_value() || quorum.value() > UINT32_MAX) {
      return iroha::expected::makeError("invalid quorum value");
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_set_account_quorum();
    m->set_account_id(a[0]);
    m->set_quorum(static_cast<uint32_t>(quorum.value()));
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_addSignatory(const NativeContext &ctx,
                               std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_add_signatory();
    m->set_account_id(a[0]);
    m->set_public_key(a[1]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_removeSignatory(const NativeContext &ctx,
                                  std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_remove_signatory();
    m->set_account_id(a[0]);
    m->set_public_key(a[1]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_createDomain(const NativeContext &ctx,
                               std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_create_domain();
    m->set_domain_id(a[0]);
    m->set_default_role(a[1]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_createAsset(const NativeContext &ctx,
                              std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 3, a); !e.has_value()) {
      return e;
    }
    auto precision = parseUint(a[2], "precision");
    if (!precision.has_value() || precision.value() > UINT32_MAX) {
      return iroha::expected::makeError("invalid precision value");
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_create_asset();
    m->set_asset_name(a[0]);
    m->set_domain_id(a[1]);
    m->set_precision(static_cast<uint32_t>(precision.value()));
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_appendRole(const NativeContext &ctx,
                             std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_append_role();
    m->set_account_id(a[0]);
    m->set_role_name(a[1]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_detachRole(const NativeContext &ctx,
                             std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_detach_role();
    m->set_account_id(a[0]);
    m->set_role_name(a[1]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_addPeer(const NativeContext &ctx,
                          std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_add_peer()->mutable_peer();
    m->set_address(a[0]);
    m->set_peer_key(a[1]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_removePeer(const NativeContext &ctx,
                             std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    cmd.mutable_remove_peer()->set_public_key(a[0]);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_getPeers(const NativeContext &ctx, std::string_view) {
    iroha::protocol::Query query;
    query.mutable_payload()->mutable_get_peers();
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(repeatedMessagesToJson(
        resp.value().peers_response().peers()));
  }

  HandlerResult h_getBlock(const NativeContext &ctx,
                           std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    auto height = parseUint(a[0], "height");
    if (!height.has_value()) {
      return iroha::expected::makeError("invalid block height");
    }
    iroha::protocol::Query query;
    query.mutable_payload()->mutable_get_block()->set_height(height.value());
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(
        messageToJson(resp.value().block_response().block()));
  }

  HandlerResult h_getRoles(const NativeContext &ctx, std::string_view) {
    iroha::protocol::Query query;
    query.mutable_payload()->mutable_get_roles();
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    std::vector<std::string> roles(
        resp.value().roles_response().roles().begin(),
        resp.value().roles_response().roles().end());
    return iroha::expected::makeValue(
        encodeStringArrayReturn(roles));
  }

  HandlerResult h_getRolePermissions(const NativeContext &ctx,
                                     std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    query.mutable_payload()
        ->mutable_get_role_permissions()
        ->set_role_id(a[0]);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    // permissions are enum values; Go's encoding/json emitted numbers,
    // proto3 JSON emits names — emit numbers for closer parity
    std::string out = "[";
    bool first = true;
    for (const auto p : resp.value().role_permissions_response()
                          .permissions()) {
      if (!first) {
        out += ",";
      }
      first = false;
      out += std::to_string(static_cast<int>(p));
    }
    out += "]";
    return stringResult(out);
  }

  HandlerResult h_grantPermission(const NativeContext &ctx,
                                  std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::GrantablePermission perm;
    if (!iroha::protocol::GrantablePermission_Parse(
            std::string(scalarArg(a[1])), &perm)) {
      return iroha::expected::makeError(
          std::format("unknown grantable permission '{}'", a[1]));
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_grant_permission();
    m->set_account_id(a[0]);
    m->set_permission(perm);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_revokePermission(const NativeContext &ctx,
                                   std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::GrantablePermission perm;
    if (!iroha::protocol::GrantablePermission_Parse(
            std::string(scalarArg(a[1])), &perm)) {
      return iroha::expected::makeError(
          std::format("unknown grantable permission '{}'", a[1]));
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_revoke_permission();
    m->set_account_id(a[0]);
    m->set_permission(perm);
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_compareAndSetAccountDetail(const NativeContext &ctx,
                                             std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 5, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_compare_and_set_account_detail();
    m->set_account_id(a[0]);
    m->set_key(a[1]);
    m->set_value(a[2]);
    if (!a[3].empty()) {
      m->set_old_value(a[3]);
    }
    if (!a[4].empty()) {
      auto check_empty = parseBool(a[4]);
      if (!check_empty.has_value()) {
        return iroha::expected::makeError(check_empty.error());
      }
      m->set_check_empty(check_empty.value());
    }
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  HandlerResult h_createRole(const NativeContext &ctx,
                             std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    std::vector<std::string> perm_names;
    try {
      perm_names = Json::parse(a[1]).get<std::vector<std::string>>();
    } catch (const Json::exception &e) {
      return iroha::expected::makeError(
          std::format("invalid permissions JSON: {}", e.what()));
    }
    iroha::protocol::Command cmd;
    auto *m = cmd.mutable_create_role();
    m->set_role_name(a[0]);
    for (const auto &name : perm_names) {
      iroha::protocol::RolePermission perm;
      if (!iroha::protocol::RolePermission_Parse(name, &perm)) {
        return iroha::expected::makeError(
            std::format("unknown role permission '{}'", name));
      }
      m->add_permissions(perm);
    }
    auto r = executeCommand(ctx, cmd);
    if (!r.has_value()) {
      return iroha::expected::makeError(r.error());
    }
    return boolResult(true);
  }

  // ------------------------------------------------------------------
  // Query handlers
  // ------------------------------------------------------------------

  HandlerResult h_getAssetBalance(const NativeContext &ctx,
                                  std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 2, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    auto *m = query.mutable_payload()->mutable_get_account_assets();
    m->set_account_id(a[0]);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    std::string balance = "0";
    const auto &assets =
        resp.value().account_assets_response().account_assets();
    for (const auto &asset : assets) {
      if (asset.asset_id() == a[1]) {
        balance = asset.balance();
        break;
      }
    }
    return stringResult(balance);
  }

  HandlerResult h_getAccountDetail(const NativeContext &ctx,
                                   std::string_view) {
    iroha::protocol::Query query;
    query.mutable_payload()->mutable_get_account_detail();
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(
        resp.value().account_detail_response().detail());
  }

  HandlerResult h_getAccount(const NativeContext &ctx,
                             std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    query.mutable_payload()->mutable_get_account()->set_account_id(a[0]);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(
        messageToJson(resp.value().account_response().account()));
  }

  HandlerResult h_getSignatories(const NativeContext &ctx,
                                 std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    query.mutable_payload()
        ->mutable_get_signatories()
        ->set_account_id(a[0]);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    const auto &keys = resp.value().signatories_response().keys();
    std::vector<std::string> result(keys.begin(), keys.end());
    return iroha::expected::makeValue(
        encodeStringArrayReturn(result));
  }

  HandlerResult h_getAssetInfo(const NativeContext &ctx,
                               std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    query.mutable_payload()
        ->mutable_get_asset_info()
        ->set_asset_id(a[0]);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(
        messageToJson(resp.value().asset_response().asset()));
  }

  /// Shared pagination-args layout:
  /// [account?] pageSize firstTxHash firstTxTime lastTxTime
  /// [firstTxHeight lastTxHeight] ordering
  void fillPagination(iroha::protocol::TxPaginationMeta *meta,
                      const std::vector<std::string> &a,
                      size_t base) {
    // a[base+0] = pageSize, a[base+1] = firstTxHash (ignored upstream),
    // a[base+2] = firstTxTime, a[base+3] = lastTxTime,
    // a[base+4] = firstTxHeight, a[base+5] = lastTxHeight,
    // a[base+6] = ordering
    fillPaginationMeta(meta,
                       a[base],
                       a[base + 2],
                       a[base + 3],
                       a[base + 4],
                       a[base + 5],
                       a[base + 6]);
  }

  HandlerResult h_getAccountTransactions(const NativeContext &ctx,
                                         std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 8, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    auto *m = query.mutable_payload()
                  ->mutable_get_account_transactions();
    m->set_account_id(a[0]);
    fillPagination(m->mutable_pagination_meta(), a, 1);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(repeatedMessagesToJson(
        resp.value().transactions_page_response().transactions()));
  }

  HandlerResult h_getPendingTransactions(const NativeContext &ctx,
                                         std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 5, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    auto *m = query.mutable_payload()
                  ->mutable_get_pending_transactions();
    // pending: pageSize firstTxHash firstTxTime lastTxTime ordering
    auto *meta = m->mutable_pagination_meta();
    auto size_res = parseUint(a[0], "page_size");
    if (size_res.has_value()) {
      meta->set_page_size(static_cast<uint32_t>(size_res.value()));
    }
    if (!a[2].empty()) {
      if (auto ms = parseUint(a[2], "first_tx_time"); ms.has_value()) {
        auto *ts = meta->mutable_first_tx_time();
        ts->set_seconds(static_cast<int64_t>(ms.value() / 1000));
        ts->set_nanos(
            static_cast<int32_t>((ms.value() % 1000) * 1000000));
      }
    }
    if (!a[3].empty()) {
      if (auto ms = parseUint(a[3], "last_tx_time"); ms.has_value()) {
        auto *ts = meta->mutable_last_tx_time();
        ts->set_seconds(static_cast<int64_t>(ms.value() / 1000));
        ts->set_nanos(
            static_cast<int32_t>((ms.value() % 1000) * 1000000));
      }
    }
    if (!a[4].empty()) {
      try {
        auto parsed = Json::parse(a[4]);
        if (parsed.is_array()) {
          auto *ord = meta->mutable_ordering();
          for (const auto &item : parsed) {
            auto *fo = ord->add_sequence();
            const std::string field =
                item.value("field", std::string{});
            const std::string direction =
                item.value("direction", std::string{});
            for (int v = 0; v <= 1; ++v) {
              if (field ==
                  iroha::protocol::Field_Name(
                      static_cast<iroha::protocol::Field>(v))) {
                fo->set_field(static_cast<iroha::protocol::Field>(v));
                break;
              }
            }
            for (int v = 0; v <= 1; ++v) {
              if (direction ==
                  iroha::protocol::Direction_Name(
                      static_cast<iroha::protocol::Direction>(v))) {
                fo->set_direction(
                    static_cast<iroha::protocol::Direction>(v));
                break;
              }
            }
          }
        }
      } catch (const Json::exception &) {
      }
    }
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(repeatedMessagesToJson(
        resp.value()
            .pending_transactions_page_response()
            .transactions()));
  }

  HandlerResult h_getAccountAssetTransactions(const NativeContext &ctx,
                                               std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 9, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    auto *m = query.mutable_payload()
                  ->mutable_get_account_asset_transactions();
    m->set_account_id(a[0]);
    m->set_asset_id(a[1]);
    fillPagination(m->mutable_pagination_meta(), a, 2);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(repeatedMessagesToJson(
        resp.value().transactions_page_response().transactions()));
  }

  HandlerResult h_getTransactions(const NativeContext &ctx,
                                  std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    std::vector<std::string> hashes;
    try {
      hashes = Json::parse(a[0]).get<std::vector<std::string>>();
    } catch (const Json::exception &e) {
      return iroha::expected::makeError(
          std::format("invalid hashes JSON: {}", e.what()));
    }
    iroha::protocol::Query query;
    auto *m = query.mutable_payload()->mutable_get_transactions();
    for (const auto &h : hashes) {
      m->add_tx_hashes(h);
    }
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(repeatedMessagesToJson(
        resp.value().transactions_response().transactions()));
  }

  HandlerResult h_getEngineReceipts(const NativeContext &ctx,
                                    std::string_view input) {
    std::vector<std::string> a;
    if (auto e = decodeArgsOrError(input, 1, a); !e.has_value()) {
      return e;
    }
    iroha::protocol::Query query;
    query.mutable_payload()
        ->mutable_get_engine_receipts()
        ->set_tx_hash(a[0]);
    setQueryMeta(query, ctx);
    auto resp = executeQuery(ctx, query);
    if (!resp.has_value()) {
      return iroha::expected::makeError(resp.error());
    }
    return stringResult(repeatedMessagesToJson(
        resp.value().engine_receipts_response().engine_receipts()));
  }

  // ------------------------------------------------------------------
  // Dispatch table: selector -> {signature, arg count, handler}
  // ------------------------------------------------------------------

  struct Entry {
    std::string_view signature;
    Handler handler;
  };

  const std::map<std::array<uint8_t, 4>, Entry> &nativeTable() {
    static const std::map<std::array<uint8_t, 4>, Entry> table = [] {
      std::map<std::array<uint8_t, 4>, Entry> t;
      auto add = [&t](std::string_view sig, Handler h) {
        t.emplace(functionSelector(sig), Entry{sig, std::move(h)});
      };
      add("getAssetBalance(string,string)", h_getAssetBalance);
      add("transferAsset(string,string,string,string,string)",
          h_transferAsset);
      add("createAccount(string,string,string)", h_createAccount);
      add("addAssetQuantity(string,string)", h_addAssetQuantity);
      add("subtractAssetQuantity(string,string)", h_subtractAssetQuantity);
      add("setAccountDetail(string,string,string)", h_setAccountDetail);
      add("getAccountDetail()", h_getAccountDetail);
      add("setAccountQuorum(string,string)", h_setAccountQuorum);
      add("addSignatory(string,string)", h_addSignatory);
      add("removeSignatory(string,string)", h_removeSignatory);
      add("createDomain(string,string)", h_createDomain);
      add("getAccount(string)", h_getAccount);
      add("createAsset(string,string,string)", h_createAsset);
      add("getSignatories(string)", h_getSignatories);
      add("getAssetInfo(string)", h_getAssetInfo);
      add("appendRole(string,string)", h_appendRole);
      add("detachRole(string,string)", h_detachRole);
      add("addPeer(string,string)", h_addPeer);
      add("removePeer(string)", h_removePeer);
      add("getPeers()", h_getPeers);
      add("getBlock(string)", h_getBlock);
      add("getRoles()", h_getRoles);
      add("getRolePermissions(string)", h_getRolePermissions);
      add("getAccountTransactions(string,string,string,string,string,"
          "string,string,string)",
          h_getAccountTransactions);
      add("getPendingTransactions(string,string,string,string,string)",
          h_getPendingTransactions);
      add("getAccountAssetTransactions(string,string,string,string,string,"
          "string,string,string,string)",
          h_getAccountAssetTransactions);
      add("grantPermission(string,string)", h_grantPermission);
      add("revokePermission(string,string)", h_revokePermission);
      add("compareAndSetAccountDetail(string,string,string,string,string)",
          h_compareAndSetAccountDetail);
      add("createRole(string,string)", h_createRole);
      add("getTransactions(string)", h_getTransactions);
      add("getEngineReceipts(string)", h_getEngineReceipts);
      return t;
    }();
    return table;
  }

}  // namespace

bool isNativeContractAddress(std::string_view hex_address) {
  // 0xA6Abc17819738299B3B2c1CE46d55c74f04E290C lowercased
  std::string lower(hex_address);
  for (auto &c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (lower.size() > 2 && lower[0] == '0' && lower[1] == 'x') {
    lower = lower.substr(2);
  }
  return lower == "a6abc17819738299b3b2c1ce46d55c74f04e290c";
}

expected::Result<std::string, std::string> callNative(
    const NativeContext &ctx, std::string_view input) {
  if (input.size() < 4) {
    return iroha::expected::makeError(
        "native call requires at least a 4-byte function selector");
  }
  std::array<uint8_t, 4> id{static_cast<uint8_t>(input[0]),
                             static_cast<uint8_t>(input[1]),
                             static_cast<uint8_t>(input[2]),
                             static_cast<uint8_t>(input[3])};
  const auto &table = nativeTable();
  const auto it = table.find(id);
  if (it == table.end()) {
    return iroha::expected::makeError(std::format(
        "unknown native function with ID {:02x}{:02x}{:02x}{:02x}",
        id[0],
        id[1],
        id[2],
        id[3]));
  }
  return it->second.handler(ctx, input.substr(4));
}

}  // namespace iroha::ametsuchi::evm
