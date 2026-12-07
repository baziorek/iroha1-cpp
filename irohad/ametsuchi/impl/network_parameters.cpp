/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ametsuchi/network_parameters.hpp"

#include <charconv>

namespace iroha {
  namespace {
    constexpr std::string_view kVoteDelayKey{"network_vote_delay"};
    constexpr std::string_view kProposalCreationTimeoutKey{
        "network_proposal_creation_timeout"};
    constexpr std::string_view kMaxRoundDelayKey{"network_max_round_delay_ms"};
    constexpr std::string_view kMaxProposalSizeKey{"network_max_proposal_size"};
    constexpr std::string_view kMaxProposalPackKey{"network_max_proposal_pack"};
    constexpr std::string_view kStaleStreamMaxRoundsKey{
        "network_stale_stream_max_rounds"};
    constexpr std::string_view kMstExpirationTimeKey{
        "network_mst_expiration_time"};

    /// Upper sanity bounds — protect against typos that would stall or
    /// overload consensus. Deliberately generous; the point is to reject
    /// garbage, not to tune.
    constexpr uint32_t kMaxDelayMs = 60u * 60u * 1000u;  // 1 hour
    constexpr uint32_t kMaxSize = 1000000u;
    constexpr uint32_t kMaxRounds = 1000000u;
    constexpr uint32_t kMaxMstExpirationMinutes = 12u * 30u * 24u * 60u;

    boost::optional<uint32_t> parseValue(std::string_view value,
                                         uint32_t max_value) {
      uint32_t parsed = 0;
      auto const *first = value.data();
      auto const *last = value.data() + value.size();
      auto const result = std::from_chars(first, last, parsed);
      if (result.ec != std::errc() || result.ptr != last || parsed == 0
          || parsed > max_value)
        return boost::none;
      return parsed;
    }
  }  // namespace

  NetworkParameters parseNetworkParameters(
      const std::map<std::string, std::string> &details) {
    NetworkParameters params;
    // `network_max_round_delay_ms` is a deprecated alias of
    // `network_proposal_creation_timeout`; the latter wins when both are
    // present and valid, mirroring IrohadConfig::getProposalCreationTimeout.
    boost::optional<uint32_t> max_round_delay_ms;
    for (auto const &[key, value] : details) {
      auto const k = std::string_view{key};
      if (k == kVoteDelayKey)
        params.vote_delay_ms = parseValue(value, kMaxDelayMs);
      else if (k == kProposalCreationTimeoutKey)
        params.proposal_creation_timeout_ms = parseValue(value, kMaxDelayMs);
      else if (k == kMaxRoundDelayKey)
        max_round_delay_ms = parseValue(value, kMaxDelayMs);
      else if (k == kMaxProposalSizeKey)
        params.max_proposal_size = parseValue(value, kMaxSize);
      else if (k == kMaxProposalPackKey)
        params.max_proposal_pack = parseValue(value, kMaxSize);
      else if (k == kStaleStreamMaxRoundsKey)
        params.stale_stream_max_rounds = parseValue(value, kMaxRounds);
      else if (k == kMstExpirationTimeKey)
        params.mst_expiration_time_min =
            parseValue(value, kMaxMstExpirationMinutes);
    }
    if (not params.proposal_creation_timeout_ms)
      params.proposal_creation_timeout_ms = max_round_delay_ms;
    return params;
  }

}  // namespace iroha
