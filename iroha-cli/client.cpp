/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "client.hpp"

#include <chrono>
#include <thread>
#include <unordered_set>

#include "model/converters/pb_common.hpp"

namespace iroha_cli {

  CliClient::CliClient(std::string target_ip, int port,
                       const std::optional<iroha_lib::TlsOptions> &tls)
      : client_(std::move(target_ip), port, tls) {}

  CliClient::Response<iroha::protocol::ToriiResponse> CliClient::sendTx(
      const iroha::protocol::Transaction &tx) {
    CliClient::Response<iroha::protocol::ToriiResponse> response;
    response.status = client_.send(tx);
    if (not response.status.ok()) {
      return response;
    }

    // Fetch the real transaction status. The status endpoint reports
    // intermediate states too (stateless/stateful validation success,
    // MST pending, ...), so poll until a final status is reached or
    // the timeout expires.
    static const std::unordered_set<iroha::protocol::TxStatus> final_statuses = {
        iroha::protocol::TxStatus::COMMITTED,
        iroha::protocol::TxStatus::REJECTED,
        iroha::protocol::TxStatus::MST_EXPIRED,
        iroha::protocol::TxStatus::STATELESS_VALIDATION_FAILED,
        iroha::protocol::TxStatus::STATEFUL_VALIDATION_FAILED};

    const auto tx_hash = iroha::hash(tx).to_hexstring();

    // Bound the whole wait: each status RPC gets its own deadline and the
    // poll loop stops at an overall deadline, so 25 attempts cannot turn
    // into an unbounded hang on a sick endpoint.
    const auto poll_deadline =
        std::chrono::system_clock::now() + std::chrono::seconds(30);
    const auto rpc_deadline = std::chrono::seconds(5);

    // The last response that actually came back from the status endpoint.
    // Failed RPCs must not overwrite it - an empty protobuf would
    // otherwise be presented as a stateless rejection.
    iroha::protocol::ToriiResponse last_valid;
    bool have_valid = false;
    bool have_final = false;

    for (int attempt = 0; attempt < 25; ++attempt) {
      const auto now = std::chrono::system_clock::now();
      if (now >= poll_deadline) {
        break;
      }
      const auto deadline = std::min(now + rpc_deadline, poll_deadline);

      iroha::protocol::ToriiResponse poll_answer;
      const auto status =
          client_.getTxStatus(tx_hash, &poll_answer, deadline);
      if (status.ok()) {
        last_valid = poll_answer;
        have_valid = true;
        if (final_statuses.count(poll_answer.tx_status()) != 0) {
          have_final = true;
          break;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    if (have_final || have_valid) {
      // Final verdict, or at least the freshest real status (e.g. still
      // MST_PENDING) - report what the endpoint actually said.
      response.answer = last_valid;
      return response;
    }

    // No verdict was ever received: report the hash with an explicit
    // unknown outcome instead of an empty response masquerading as a
    // rejection.
    response.answer.set_tx_hash(tx_hash);
    response.answer.set_tx_status(iroha::protocol::UNKNOWN_STATUS);
    return response;
  }

  CliClient::Response<iroha::protocol::QueryResponse> CliClient::sendQuery(
      const iroha::protocol::Query &query) {
    CliClient::Response<iroha::protocol::QueryResponse> response;
    response.status = client_.sendQuery(query, &response.answer);
    return response;
  }

  CliClient::Response<iroha::protocol::ToriiResponse> CliClient::getTxStatus(
      const std::string &tx_hash) {
    CliClient::Response<iroha::protocol::ToriiResponse> response;
    response.status = client_.getTxStatus(tx_hash, &response.answer);
    return response;
  }

}  // namespace iroha_cli
