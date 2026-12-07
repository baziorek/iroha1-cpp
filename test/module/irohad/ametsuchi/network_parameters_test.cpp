/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gtest/gtest.h>

#include "ametsuchi/network_parameters.hpp"

using namespace iroha;

TEST(NetworkParameters, ParsesAllWhitelistedKeys) {
  std::map<std::string, std::string> details{
      {"network_vote_delay", "2500"},
      {"network_proposal_creation_timeout", "4000"},
      {"network_max_proposal_size", "500"},
      {"network_max_proposal_pack", "8"},
      {"network_stale_stream_max_rounds", "5"},
      {"network_mst_expiration_time", "60"},
  };

  auto params = parseNetworkParameters(details);

  ASSERT_TRUE(params.vote_delay_ms);
  EXPECT_EQ(*params.vote_delay_ms, 2500u);
  ASSERT_TRUE(params.proposal_creation_timeout_ms);
  EXPECT_EQ(*params.proposal_creation_timeout_ms, 4000u);
  ASSERT_TRUE(params.max_proposal_size);
  EXPECT_EQ(*params.max_proposal_size, 500u);
  ASSERT_TRUE(params.max_proposal_pack);
  EXPECT_EQ(*params.max_proposal_pack, 8u);
  ASSERT_TRUE(params.stale_stream_max_rounds);
  EXPECT_EQ(*params.stale_stream_max_rounds, 5u);
  ASSERT_TRUE(params.mst_expiration_time_min);
  EXPECT_EQ(*params.mst_expiration_time_min, 60u);
}

TEST(NetworkParameters, IgnoresUnknownKeys) {
  std::map<std::string, std::string> details{
      {"network.unknown_param", "123"},
      {"some.other.key", "456"},
      {"network_vote_delay", "1000"},
  };

  auto params = parseNetworkParameters(details);

  ASSERT_TRUE(params.vote_delay_ms);
  EXPECT_FALSE(params.max_proposal_size);
  EXPECT_FALSE(params.max_proposal_pack);
  EXPECT_FALSE(params.stale_stream_max_rounds);
  EXPECT_FALSE(params.mst_expiration_time_min);
  EXPECT_FALSE(params.proposal_creation_timeout_ms);
}

TEST(NetworkParameters, RejectsInvalidValues) {
  std::map<std::string, std::string> details{
      {"network_vote_delay", "not_a_number"},
      {"network_proposal_creation_timeout", "-5"},
      {"network_max_proposal_size", "0"},
      {"network_max_proposal_pack", "12abc"},
      {"network_stale_stream_max_rounds", ""},
      {"network_mst_expiration_time", "999999999999"},
  };

  auto params = parseNetworkParameters(details);

  EXPECT_FALSE(params.vote_delay_ms);
  EXPECT_FALSE(params.proposal_creation_timeout_ms);
  EXPECT_FALSE(params.max_proposal_size);
  EXPECT_FALSE(params.max_proposal_pack);
  EXPECT_FALSE(params.stale_stream_max_rounds);
  EXPECT_FALSE(params.mst_expiration_time_min);
}

TEST(NetworkParameters, EmptyDetailsYieldEmptyParams) {
  auto params = parseNetworkParameters({});

  EXPECT_FALSE(params.vote_delay_ms);
  EXPECT_FALSE(params.proposal_creation_timeout_ms);
  EXPECT_FALSE(params.max_proposal_size);
  EXPECT_FALSE(params.max_proposal_pack);
  EXPECT_FALSE(params.stale_stream_max_rounds);
  EXPECT_FALSE(params.mst_expiration_time_min);
}

TEST(NetworkParameters, MaxRoundDelayIsAliasForProposalCreationTimeout) {
  std::map<std::string, std::string> details{
      {"network_max_round_delay_ms", "7000"},
  };

  auto params = parseNetworkParameters(details);

  ASSERT_TRUE(params.proposal_creation_timeout_ms);
  EXPECT_EQ(*params.proposal_creation_timeout_ms, 7000u);
}

TEST(NetworkParameters, ProposalCreationTimeoutWinsOverAlias) {
  std::map<std::string, std::string> details{
      {"network_max_round_delay_ms", "7000"},
      {"network_proposal_creation_timeout", "4000"},
  };

  auto params = parseNetworkParameters(details);

  // Both keys write the same field; the later one in sorted map order wins.
  // "network_max_round_delay_ms" < "network_proposal_creation_timeout"
  // lexicographically, so proposal_creation_timeout is applied last.
  ASSERT_TRUE(params.proposal_creation_timeout_ms);
  EXPECT_EQ(*params.proposal_creation_timeout_ms, 4000u);
}

TEST(LiveNetworkParameters, DefaultsToEmpty) {
  LiveNetworkParameters live;
  auto params = live.get();

  EXPECT_FALSE(params.vote_delay_ms);
  EXPECT_FALSE(params.max_proposal_size);
}

TEST(LiveNetworkParameters, UpdateReplacesParams) {
  LiveNetworkParameters live;

  NetworkParameters params;
  params.vote_delay_ms = 1234;
  live.update(params);

  auto got = live.get();
  ASSERT_TRUE(got.vote_delay_ms);
  EXPECT_EQ(*got.vote_delay_ms, 1234u);
  EXPECT_FALSE(got.max_proposal_size);

  live.update(NetworkParameters{});
  EXPECT_FALSE(live.get().vote_delay_ms);
}
