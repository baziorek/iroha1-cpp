#include "model/Tx.hpp"

#include <iostream>

int main() {
  iroha_lib::Tx transaction("alice@test", {}, 1234);
  transaction.transferAsset("alice@test", "bob@test", "usd#test", "invoice", "2.50");

  iroha::protocol::Transaction decoded;
  if (!decoded.ParseFromString(transaction.getTransaction().SerializeAsString()))
    return 1;
  const auto &payload = decoded.payload().reduced_payload();
  if (payload.creator_account_id() != "alice@test" || payload.commands_size() != 1)
    return 1;
  const auto &transfer = payload.commands(0).transfer_asset();
  if (transfer.src_account_id() != "alice@test" || transfer.dest_account_id() != "bob@test"
      || transfer.asset_id() != "usd#test" || transfer.amount() != "2.50")
    return 1;
  std::cout << "SDK transfer round trip: " << transfer.src_account_id() << " -> "
            << transfer.dest_account_id() << " (" << transfer.amount() << ' '
            << transfer.asset_id() << ")\n";
}
