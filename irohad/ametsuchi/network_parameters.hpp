/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_NETWORK_PARAMETERS_HPP
#define IROHA_NETWORK_PARAMETERS_HPP

#include <boost/optional.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace iroha {

  /**
   * Account whose details carry on-chain network parameter overrides.
   * Parameters are set with the regular SetAccountDetail command, e.g.:
   *   setAccountDetail config@test network_vote_delay 3000
   * Values take effect from the next committed block on every node.
   * Keys use underscores because the SetAccountDetail DetailKey
   * validator only allows [A-Za-z0-9_].
   */
  inline constexpr std::string_view kNetworkConfigAccountId{"config@test"};

  /**
   * On-chain network parameters. Each field is optional: an absent field
   * means "fall back to the node-local iroha.conf value", so iroha.conf
   * remains the source of defaults and the chain only carries overrides.
   *
   * Units follow iroha.conf semantics:
   *  - *_ms        — milliseconds
   *  - mst_expiration_time_min — minutes
   */
  struct NetworkParameters {
    boost::optional<uint32_t> vote_delay_ms;
    boost::optional<uint32_t> proposal_creation_timeout_ms;
    boost::optional<uint32_t> max_proposal_size;
    boost::optional<uint32_t> max_proposal_pack;
    boost::optional<uint32_t> stale_stream_max_rounds;
    boost::optional<uint32_t> mst_expiration_time_min;
  };

  /**
   * Parses whitelisted `network_*` account-detail keys into
   * NetworkParameters. Unknown keys and invalid values are ignored.
   * `network_max_round_delay_ms` is accepted as a deprecated alias of
   * `network_proposal_creation_timeout` (mirroring iroha.conf, where
   * max_round_delay_ms is the predecessor of proposal_creation_timeout).
   */
  NetworkParameters parseNetworkParameters(
      const std::map<std::string, std::string> &details);

  /**
   * Thread-safe holder for the latest on-chain network parameters.
   * Long-lived components (ordering service, timers, transports) read it
   * at point of use; the application updates it whenever a new
   * LedgerState is applied, so changes propagate to every node at the
   * same block height.
   */
  class LiveNetworkParameters {
   public:
    LiveNetworkParameters() = default;

    // Defined inline so that consumers in libraries which do not link
    // ametsuchi (e.g. yac tests) can use the holder.
    void update(NetworkParameters params) {
      std::unique_lock lock(mutex_);
      params_ = std::move(params);
    }

    NetworkParameters get() const {
      std::shared_lock lock(mutex_);
      return params_;
    }

   private:
    mutable std::shared_mutex mutex_;
    NetworkParameters params_;
  };

}  // namespace iroha

#endif  // IROHA_NETWORK_PARAMETERS_HPP
