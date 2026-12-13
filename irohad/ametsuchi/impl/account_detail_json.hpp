/**
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_AMETSUCHI_ACCOUNT_DETAIL_JSON_HPP
#define IROHA_AMETSUCHI_ACCOUNT_DETAIL_JSON_HPP

#include <string>
#include <string_view>

namespace iroha::ametsuchi {
  std::string postgresDetailValue(const std::string &value);
  std::string publicPostgresDetails(std::string data);
  void appendRocksDetailValue(std::string &json, std::string_view value);
}  // namespace iroha::ametsuchi

#endif
