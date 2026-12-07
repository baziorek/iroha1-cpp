/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef IROHA_TIMER_IMPL_HPP
#define IROHA_TIMER_IMPL_HPP

#include "ametsuchi/network_parameters.hpp"
#include "consensus/yac/timer.hpp"

#include <chrono>
#include <memory>

namespace iroha::consensus::yac {
  class TimerImpl : public Timer {
   public:
    /**
     * Constructor
     * @param delay_milliseconds default delay before the next method
     * invoke; overridden at runtime by the on-chain
     * `network.vote_delay` parameter when present
     * @param live_params optional holder with the current on-chain
     * network parameters
     */
    TimerImpl(std::chrono::milliseconds delay_milliseconds,
              std::shared_ptr<iroha::LiveNetworkParameters> live_params =
                  nullptr);

    void invokeAfterDelay(std::function<void()> handler) override;

   private:
    std::chrono::milliseconds delay_milliseconds_;
    std::shared_ptr<iroha::LiveNetworkParameters> live_params_;
  };
}  // namespace iroha::consensus::yac

#endif  // IROHA_TIMER_IMPL_HPP
