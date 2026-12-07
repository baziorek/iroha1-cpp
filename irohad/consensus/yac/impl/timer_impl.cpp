/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "consensus/yac/impl/timer_impl.hpp"

#include "main/subscription.hpp"

using iroha::consensus::yac::TimerImpl;

TimerImpl::TimerImpl(std::chrono::milliseconds delay_milliseconds,
                     std::shared_ptr<iroha::LiveNetworkParameters> live_params)
    : delay_milliseconds_(delay_milliseconds),
      live_params_(std::move(live_params)) {}

void TimerImpl::invokeAfterDelay(std::function<void()> handler) {
  auto delay = delay_milliseconds_;
  if (live_params_)
    if (auto vote_delay = live_params_->get().vote_delay_ms; vote_delay)
      delay = std::chrono::milliseconds(*vote_delay);
  getSubscription()->dispatcher()->addDelayed(SubscriptionEngineHandlers::kYac,
                                              delay,
                                              std::move(handler));
}
