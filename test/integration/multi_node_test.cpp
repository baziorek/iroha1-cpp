/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

#include "backend/protobuf/block.hpp"
#include "backend/protobuf/query_responses/proto_query_response.hpp"
#include "module/shared_model/builders/protobuf/block.hpp"
#include "builders/protobuf/transaction.hpp"
#include "datetime/time.hpp"
#include "framework/common_constants.hpp"
#include "framework/crypto_literals.hpp"
#include "framework/integration_framework/integration_test_framework.hpp"
#include "integration/acceptance/acceptance_fixture.hpp"
#include "module/shared_model/cryptography/crypto_defaults.hpp"
#include "common/visitor.hpp"
#include "interfaces/query_responses/account_response.hpp"

using namespace common_constants;
using namespace integration_framework;
using namespace shared_model;
using namespace std::chrono_literals;

namespace {

/// Second consensus participant keypair (node identity, not an account).
const auto kNode2Keypair =
    crypto::DefaultCryptoAlgorithmType::generateKeypair();

/**
 * Builds a genesis block shared by both nodes: admin account on node1's
 * keypair plus both peers in the peer list, so YAC consensus requires
 * votes from both nodes.
 */
shared_model::proto::Block makeTwoNodeGenesis(
    const std::string &node1_address,
    const std::string &node2_address) {
  interface::RolePermissionSet all_perms{};
  for (size_t i = 0; i < all_perms.size(); ++i) {
    all_perms.set(
        static_cast<interface::permissions::Role>(i));
  }

  auto genesis_tx =
      proto::TransactionBuilder()
          .creatorAccountId(kAdminId)
          .createdTime(iroha::time::now())
          .addPeer(node1_address,
                   interface::types::PublicKeyHexStringView{
                       kAdminKeypair.publicKey()})
          .addPeer(node2_address,
                   interface::types::PublicKeyHexStringView{
                       kNode2Keypair.publicKey()})
          .createRole(kAdminRole, all_perms)
          .createRole(kDefaultRole, {})
          .createDomain(kDomain, kDefaultRole)
          .createAccount(
              kAdminName,
              kDomain,
              interface::types::PublicKeyHexStringView{
                   kAdminKeypair.publicKey()})
          .detachRole(kAdminId, kDefaultRole)
          .appendRole(kAdminId, kAdminRole)
          .createAsset(kAssetName, kDomain, 1)
          .quorum(1)
          .build()
          .signAndAddSignature(kAdminKeypair)
          .finish();

  return proto::BlockBuilder()
      .transactions(
          std::vector<proto::Transaction>{genesis_tx})
      .height(1)
      .prevHash(
          shared_model::crypto::DefaultHashProvider::makeHash(crypto::Blob("")))
      .createdTime(iroha::time::now())
      .build()
      .signAndAddSignature(kAdminKeypair)
      .finish();
}

}  // namespace

class MultiNodeTest : public AcceptanceFixture {};

/**
 * @given two real Iroha instances peered via a shared genesis block
 * @when a transaction is committed on node1
 * @then node2 replicates the state and serves queries for it
 */
TEST_F(MultiNodeTest, StateReplicationBetweenRealNodes) {
  // RocksDb only: running two Postgres-backed instances would need two
  // databases; RocksDB keeps each node fully self-contained.
  IntegrationTestFramework node1(1, iroha::StorageType::kRocksDb);
  IntegrationTestFramework node2(1, iroha::StorageType::kRocksDb);

  const auto genesis = makeTwoNodeGenesis(node1.getAddress(),
                                          node2.getAddress());

  node1.setInitialState(kAdminKeypair, genesis);
  node2.setInitialState(kNode2Keypair, genesis);

  // user creation tx committed through 2-node consensus on node1
  node1.sendTxAwait(makeUserWithPerms({}),
                    [](auto &block) {
                      ASSERT_EQ(block->transactions().size(), 1);
                    });

  // node2 must learn about the new account via block replication;
  // poll until the account query succeeds or time out. The query is
  // rebuilt each iteration so its hash differs and it does not hit the
  // torii query cache.
  bool replicated = false;
  for (int i = 0; i < 100 && !replicated; ++i) {
    const auto account_query = complete(
        baseQry(kAdminId).getAccount(kUserId), kAdminKeypair);
    try {
      node2.sendQuery(account_query, [&](const auto &general_response) {
        if (iroha::get_wrapped<interface::AccountResponse>(
                &general_response.get())) {
          replicated = true;
        }
      });
    } catch (...) {
      // node2 may not have the account yet - keep polling
    }
    if (!replicated) {
      std::this_thread::sleep_for(100ms);
    }
  }
  ASSERT_TRUE(replicated)
      << "node2 did not replicate account " << kUserId << " in time";
}
