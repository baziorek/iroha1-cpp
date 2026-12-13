/**
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/impl/account_detail_json.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>

#include "common/hexutils.hpp"

namespace iroha::ametsuchi {
  namespace {
    constexpr char kNulValueTag[] = "$iroha_nul_hex";
  }

  std::string postgresDetailValue(const std::string &value) {
    // Keep the historical representation (including JSON escapes) for
    // existing values. A jsonb string cannot contain U+0000, even escaped.
    if (value.find('\0') == std::string::npos) {
      return '"' + value + '"';
    }
    return nlohmann::json({{kNulValueTag, bytestringToHexstring(value)}})
        .dump();
  }

  std::string publicPostgresDetails(std::string data) {
    if (data.find(kNulValueTag) == std::string::npos) {
      return data;
    }
    auto details = nlohmann::ordered_json::parse(data);
    bool changed = false;
    for (auto &writer : details) {
      for (auto &value : writer) {
        if (value.is_object() && value.size() == 1
            && value.contains(kNulValueTag)) {
          auto decoded = hexstringToBytestring(
              value.at(kNulValueTag).get_ref<const std::string &>());
          if (!decoded || decoded->find('\0') == std::string::npos) {
            throw std::invalid_argument("Invalid NUL-bearing account detail");
          }
          value = std::move(*decoded);
          changed = true;
        }
      }
    }
    if (changed) {
      return details.dump();
    }
    return data;
  }

  void appendRocksDetailValue(std::string &json, std::string_view value) {
    if (value.find('\0') != std::string_view::npos) {
      json += nlohmann::json(value).dump();
    } else {
      json += '"';
      json += value;
      json += '"';
    }
  }
}  // namespace iroha::ametsuchi
