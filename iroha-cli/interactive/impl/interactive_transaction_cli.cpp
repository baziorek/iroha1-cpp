/**
 * Copyright Soramitsu Co., Ltd. All Rights Reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "interactive/interactive_transaction_cli.hpp"
#include "interactive/proto_json_io.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <tuple>
#include <unordered_set>
#include <utility>

#ifdef _WIN32
#include <process.h>
#else
#include <sys/wait.h>
#endif

#include <nlohmann/json.hpp>

#include "client.hpp"
#include "datetime/time.hpp"
#include "grpc_response_handler.hpp"
#include "logger/logger.hpp"
#include "model/converters/json_common.hpp"
#include "model/converters/json_transaction_factory.hpp"
#include "model/converters/pb_common.hpp"
#include "model/converters/pb_transaction_factory.hpp"
#include "parser/parser.hpp"  // for parser::ParseValue

namespace iroha_cli {
  namespace interactive {
    namespace {
      using iroha::protocol::GrantablePermission;
      using iroha::protocol::RolePermission;

      std::shared_ptr<TxCommandApplier> makeApplier(
          TxCommandApplier applier) {
        return std::make_shared<TxCommandApplier>(std::move(applier));
      }

      /**
       * Map of permission names accepted by grant_perm/revoke_perm
       * commands to protobuf GrantablePermission values.
       */
      const std::unordered_map<std::string, GrantablePermission> &
      grantablePermissions() {
        static const std::unordered_map<std::string, GrantablePermission>
            permissions = {
                {"can_add_my_signatory",
                 GrantablePermission::can_add_my_signatory},
                {"can_remove_my_signatory",
                 GrantablePermission::can_remove_my_signatory},
                {"can_set_my_quorum",
                 GrantablePermission::can_set_my_quorum},
                {"can_set_my_account_detail",
                 GrantablePermission::can_set_my_account_detail},
                {"can_set_detail",
                 GrantablePermission::can_set_my_account_detail},
                {"can_transfer_my_assets",
                 GrantablePermission::can_transfer_my_assets},
                {"can_transfer",
                 GrantablePermission::can_transfer_my_assets},
            };
        return permissions;
      }

      boost::optional<GrantablePermission> parseGrantablePermission(
          const std::string &name) {
        auto it = grantablePermissions().find(name);
        if (it == grantablePermissions().end()) {
          return boost::none;
        }
        return it->second;
      }

      // ------------------------------------------------------------------
      // Solidity compilation helpers (deploy_contract command)
      // ------------------------------------------------------------------

      std::string shellQuote(const std::string &value) {
        std::string out = "'";
        for (char c : value) {
          if (c == '\'') {
            out += "'\\''";
          } else {
            out += c;
          }
        }
        out += "'";
        return out;
      }

      int systemExitCode(int status) {
#ifdef _WIN32
        return status;
#else
        if (WIFEXITED(status)) {
          return WEXITSTATUS(status);
        }
        return -1;
#endif
      }

      /// True when `path --version` runs successfully and prints a solc
      /// version banner.
      bool solcVersionOk(const std::string &path) {
        const auto cmd = shellQuote(path) + " --version >/dev/null 2>&1";
        return systemExitCode(std::system(cmd.c_str())) == 0;
      }

      /// Locate a solc binary: `solc` on PATH first, then the newest
      /// py-solc-x install under ~/.solcx/solc-v*.
      std::string findSolcBinary() {
        if (solcVersionOk("solc")) {
          return "solc";
        }
        const char *home = std::getenv("HOME");
        if (home == nullptr) {
          return {};
        }
        const std::filesystem::path dir =
            std::filesystem::path(home) / ".solcx";
        std::vector<std::filesystem::path> candidates;
        std::error_code ec;
        if (std::filesystem::is_directory(dir, ec)) {
          for (const auto &entry :
               std::filesystem::directory_iterator(dir, ec)) {
            const auto name = entry.path().filename().string();
            if (name.rfind("solc-v", 0) == 0 &&
                std::filesystem::is_regular_file(entry.path(), ec)) {
              candidates.push_back(entry.path());
            }
          }
        }
        const auto versionOf = [](const std::filesystem::path &p) {
          // "solc-v0.8.26+commit..." -> (0, 8, 26)
          auto v = p.filename().string().substr(6);
          std::vector<int> parts;
          std::string num;
          for (char c : v) {
            if (c >= '0' && c <= '9') {
              num += c;
            } else if (!num.empty()) {
              parts.push_back(std::stoi(num));
              num.clear();
            }
            if (parts.size() == 3) {
              break;
            }
          }
          if (!num.empty() && parts.size() < 3) {
            parts.push_back(std::stoi(num));
          }
          while (parts.size() < 3) {
            parts.push_back(0);
          }
          return std::make_tuple(parts[0], parts[1], parts[2]);
        };
        std::sort(candidates.begin(),
                  candidates.end(),
                  [&versionOf](const auto &a, const auto &b) {
                    return versionOf(a) > versionOf(b);
                  });
        for (const auto &candidate : candidates) {
          if (solcVersionOk(candidate.string())) {
            return candidate.string();
          }
        }
        return {};
      }

      std::filesystem::path tempFilePath(const std::string &suffix) {
        static std::atomic<uint64_t> counter{0};
        const auto id = counter.fetch_add(1);
        return std::filesystem::temp_directory_path() /
               ("iroha_cli_" + std::to_string(id) + suffix);
      }

      /// Run `solc --combined-json bin` on `sol_file`.
      /// Tries `--evm-version shanghai` first (the newest EVM evmone
      /// supports); falls back to the compiler default for solc versions
      /// that do not know the value.
      iroha::expected::Result<std::string, std::string> compileSolidity(
          const std::string &solc, const std::string &sol_file) {
        for (int attempt = 0; attempt < 2; ++attempt) {
          const bool use_evm_version = (attempt == 0);
          const auto out_path = tempFilePath(".json");
          const auto err_path = tempFilePath(".log");
          std::string cmd = shellQuote(solc) +
                            " --combined-json bin --optimize";
          if (use_evm_version) {
            cmd += " --evm-version shanghai";
          }
          cmd += " " + shellQuote(sol_file) + " >" +
                 shellQuote(out_path.string()) + " 2>" +
                 shellQuote(err_path.string());
          const int rc = systemExitCode(std::system(cmd.c_str()));

          std::string json;
          {
            std::ifstream in(out_path, std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            json = ss.str();
          }
          std::string err;
          {
            std::ifstream in(err_path);
            std::ostringstream ss;
            ss << in.rdbuf();
            err = ss.str();
          }
          std::error_code ec;
          std::filesystem::remove(out_path, ec);
          std::filesystem::remove(err_path, ec);

          if (rc == 0) {
            return iroha::expected::makeValue(std::move(json));
          }
          if (attempt == 0) {
            // Older solc does not accept "shanghai"; retry with defaults.
            continue;
          }
          return iroha::expected::makeError(
              "solc failed:\n" + (err.empty() ? json : err));
        }
        return iroha::expected::makeError("solc failed");
      }

      /// Parse `solc --combined-json bin` output and return all deployable
      /// contracts as (key, creation-bytecode-hex) pairs. The key has the
      /// form "<source>:<ContractName>".
      iroha::expected::Result<
          std::vector<std::pair<std::string, std::string>>,
          std::string>
      extractContracts(const std::string &json) {
        nlohmann::json doc;
        try {
          doc = nlohmann::json::parse(json);
        } catch (const nlohmann::json::exception &e) {
          return iroha::expected::makeError(
              std::string("cannot parse solc output: ") + e.what());
        }
        const auto contracts_it = doc.find("contracts");
        if (contracts_it == doc.end() || !contracts_it->is_object()) {
          return iroha::expected::makeError(
              "solc output does not contain contracts");
        }

        std::vector<std::pair<std::string, std::string>> result;
        for (const auto &[key, value] : contracts_it->items()) {
          std::string bin;
          if (value.is_object()) {
            if (auto it = value.find("bin");
                it != value.end() && it->is_string()) {
              bin = it->get<std::string>();
            }
          }
          if (bin.empty() || bin == "0x") {
            continue;
          }
          if (bin.rfind("0x", 0) == 0) {
            bin = bin.substr(2);
          }
          result.emplace_back(key, std::move(bin));
        }
        if (result.empty()) {
          return iroha::expected::makeError(
              "no deployable contract found in the sources");
        }
        return iroha::expected::makeValue(std::move(result));
      }

      /// Read a multiline Solidity source from stdin. The input ends with
      /// a line containing only a dot or EOF.
      std::string readPastedSource() {
        std::cout << "Paste the Solidity source code, then a line "
                     "containing only '.' to finish:"
                  << std::endl;
        std::string source;
        std::string line;
        while (std::getline(std::cin, line)) {
          if (line == ".") {
            break;
          }
          source += line;
          source += '\n';
        }
        return source;
      }

      bool isHexString(const std::string &value) {
        return !value.empty() &&
               std::all_of(value.begin(),
                           value.end(),
                           [](unsigned char c) {
                             return std::isxdigit(c) != 0;
                           });
      }

      /// Strip an optional 0x prefix from hex input.
      std::string stripHexPrefix(std::string value) {
        if (value.rfind("0x", 0) == 0 || value.rfind("0X", 0) == 0) {
          value = value.substr(2);
        }
        return value;
      }
    }  // namespace

    void InteractiveTransactionCli::createCommandMenu() {
      commands_description_map_ = {
          {ADD_ASSET_QTY, "Add Asset Quantity"},
          {ADD_PEER, "Add Peer to Iroha Network"},
          {ADD_SIGN, "Add Signatory to Account"},
          {CREATE_ACC, "Create Account"},
          {CREATE_DOMAIN, "Create Domain"},
          {CREATE_ASSET, "Create Asset"},
          {REMOVE_SIGN, "Remove Signatory"},
          {SET_QUO, "Set Account Quorum"},
          {SUB_ASSET_QTY, "Subtract Assets Quantity"},
          {TRAN_ASSET, "Transfer Assets"},
          {CREATE_ROLE, "Create new role"},
          {APPEND_ROLE, "Add new role to account"},
          {DETACH_ROLE, "Detach role from account"},
          {GRANT_PERM, "Grant permission over your account"},
          {REVOKE_PERM, "Revoke permission from account"},
          {SET_ACC_KV, "Set account key/value detail"},
          {DEPLOY_CONTRACT,
           "Deploy smart contract from Solidity source (needs solc)"},
          {CALL_CONTRACT, "Call deployed smart contract (EVM)"}
          // commands_description_map_
      };

      const auto acc_id = "Account Id";
      const auto ast_id = "Asset Id";
      const auto dom_id = "Domain Id";
      const auto add_amount_str = "Amount to add, e.g 123.456";
      const auto sub_amount_str = "Amount to subtract, e.g 123.456";
      const auto transfer_amount_str = "Amount to transfer, e.g 123.456";
      const auto peer_id = "Full address of a peer";
      const auto pub_key = "Public Key";
      const auto acc_name = "Account Name";
      const auto ast_name = "Asset name";
      const auto ast_precision = "Asset precision";
      const auto quorum = "Quorum";
      const auto role = "Role name";
      const auto perm = "Permission name";

      const auto can_read_self = "Can read all information about their account";
      const auto can_edit_self = "Can change their quorum/signatory";
      const auto can_read_all = "Can read all other accounts";
      const auto can_transfer_receive = "Can receive/transfer assets";
      const auto can_asset_creator = "Can create/add new assets";
      const auto can_roles = "Can create/append roles";
      const auto can_create_domain = "Can create domain";
      const auto can_create_account = "Can create account";

      command_params_map_ = {
          {ADD_ASSET_QTY, makeParamsDescription({ast_id, add_amount_str})},
          {ADD_PEER, makeParamsDescription({peer_id, pub_key})},
          {ADD_SIGN, makeParamsDescription({acc_id, pub_key})},
          {CREATE_ACC, makeParamsDescription({acc_name, dom_id, pub_key})},
          {CREATE_DOMAIN,
           makeParamsDescription({dom_id, std::string("Default ") + role})},
          {CREATE_ASSET,
           makeParamsDescription({ast_name, dom_id, ast_precision})},
          {REMOVE_SIGN, makeParamsDescription({acc_id, pub_key})},
          {SET_QUO, makeParamsDescription({acc_id, quorum})},
          {SUB_ASSET_QTY, makeParamsDescription({ast_id, sub_amount_str})},
          {TRAN_ASSET,
           makeParamsDescription({std::string("Src") + acc_id,
                                  std::string("Dest") + acc_id,
                                  ast_id,
                                  transfer_amount_str})},
          {CREATE_ROLE,
           makeParamsDescription({role,
                                  can_read_self,
                                  can_edit_self,
                                  can_read_all,
                                  can_transfer_receive,
                                  can_asset_creator,
                                  can_create_domain,
                                  can_roles,
                                  can_create_account})},
          {APPEND_ROLE, makeParamsDescription({acc_id, role})},
          {DETACH_ROLE, makeParamsDescription({acc_id, role})},
          {GRANT_PERM, makeParamsDescription({acc_id, perm})},
          {REVOKE_PERM, makeParamsDescription({acc_id, perm})},
          {SET_ACC_KV, makeParamsDescription({acc_id, "key", "value"})},
          {DEPLOY_CONTRACT,
           makeParamsDescription(
               {".sol file path or 'paste' to enter source code"})},
          {CALL_CONTRACT,
           makeParamsDescription({"contract address (hex)",
                                  "call data (hex, e.g. function selector "
                                  "+ ABI args)"})}
          // command parameters descriptions
      };

      command_handlers_ = {
          {ADD_ASSET_QTY, &InteractiveTransactionCli::parseAddAssetQuantity},
          {ADD_PEER, &InteractiveTransactionCli::parseAddPeer},
          {ADD_SIGN, &InteractiveTransactionCli::parseAddSignatory},
          {CREATE_ACC, &InteractiveTransactionCli::parseCreateAccount},
          {CREATE_DOMAIN, &InteractiveTransactionCli::parseCreateDomain},
          {CREATE_ASSET, &InteractiveTransactionCli::parseCreateAsset},
          {REMOVE_SIGN, &InteractiveTransactionCli::parseRemoveSignatory},
          {SET_QUO, &InteractiveTransactionCli::parseSetQuorum},
          {SUB_ASSET_QTY,
           &InteractiveTransactionCli::parseSubtractAssetQuantity},
          {TRAN_ASSET, &InteractiveTransactionCli::parseTransferAsset},
          {CREATE_ROLE, &InteractiveTransactionCli::parseCreateRole},
          {APPEND_ROLE, &InteractiveTransactionCli::parseAppendRole},
          {DETACH_ROLE, &InteractiveTransactionCli::parseDetachRole},
          {GRANT_PERM, &InteractiveTransactionCli::parseGrantPermission},
          {REVOKE_PERM, &InteractiveTransactionCli::parseRevokePermission},
          {SET_ACC_KV, &InteractiveTransactionCli::parseSetAccountDetail},
          {DEPLOY_CONTRACT, &InteractiveTransactionCli::parseDeployContract},
          {CALL_CONTRACT, &InteractiveTransactionCli::parseCallContract}
          // Command parsers
      };

      commands_menu_ = formMenu(
          command_handlers_, command_params_map_, commands_description_map_);
      // Add "go back" option
      addBackOption(commands_menu_);
    }

    void InteractiveTransactionCli::createResultMenu() {
      // --- Add result menu points ---

      auto result_desciption = getCommonDescriptionMap();
      const auto ADD_CMD = "add";

      result_desciption.insert(
          {ADD_CMD, "Add one more command to the transaction"});
      result_desciption.insert(
          {BACK_CODE, "Go back and start a new transaction"});

      result_params_map = getCommonParamsMap(default_peer_ip_, default_port_);

      result_params_map.insert({ADD_CMD, {}});
      result_params_map.insert({BACK_CODE, {}});

      result_handlers_ = {
          {SAVE_CODE, &InteractiveTransactionCli::parseSaveFile},
          {SEND_CODE, &InteractiveTransactionCli::parseSendToIroha},
          {ADD_CMD, &InteractiveTransactionCli::parseAddCommand},
          {BACK_CODE, &InteractiveTransactionCli::parseGoBack}
          // Parsers for result
      };

      result_menu_ =
          formMenu(result_handlers_, result_params_map, result_desciption);
    }

    InteractiveTransactionCli::InteractiveTransactionCli(
        const std::string &creator_account,
        const std::string &default_peer_ip,
        int default_port,
        const iroha::keypair_t &keypair,
        logger::LoggerManagerTreePtr response_handler_log_manager,
        logger::LoggerPtr log,
        const std::optional<iroha_lib::TlsOptions> &tls)
        : current_context_(MAIN),
          creator_(creator_account),
          default_peer_ip_(default_peer_ip),
          default_port_(default_port),
          keypair_(keypair),
          tls_(tls),
          response_handler_log_manager_(
              std::move(response_handler_log_manager)),
          log_(std::move(log)) {
      createCommandMenu();
      createResultMenu();
    }

    void InteractiveTransactionCli::run() {
      bool is_parsing = true;
      current_context_ = MAIN;
      printMenu("Forming a new transactions, choose command to add: ",
                commands_menu_);
      // Creating a new transaction
      while (is_parsing) {
        auto line = promptString("> ");
        if (not line) {
          // The promtSting returns error, terminating symbol
          is_parsing = false;
          break;
        }
        switch (current_context_) {
          case MAIN:
            is_parsing = parseCommand(line.value());
            break;
          case RESULT:
            is_parsing = parseResult(line.value());
            break;
          default:
            // shouldn't get here
            BOOST_ASSERT_MSG(false, "not implemented");
            break;
        }
      }
    }

    bool InteractiveTransactionCli::parseCommand(std::string line) {
      if (isBackOption(line)) {
        // Switch current context
        return false;
      }

      auto res = handleParse<std::shared_ptr<TxCommandApplier>>(
          this, line, command_handlers_, command_params_map_);

      // Parsers signal failure with a null shared_ptr, which still
      // produces an engaged optional - reject it here before it is
      // queued and dereferenced later.
      if (not res || not res.value()) {
        // Continue parsing
        return true;
      }

      commands_.push_back(res.value());
      current_context_ = RESULT;
      printMenu("Command is formed. Choose what to do:", result_menu_);
      return true;
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseCreateRole(
        std::vector<std::string> params) {
      auto role = params[0];
      auto read_self = parser::parseValue<bool>(params[1]);
      auto edit_self = parser::parseValue<bool>(params[2]);
      auto read_all = parser::parseValue<bool>(params[3]);
      auto transfer_receive = parser::parseValue<bool>(params[4]);
      auto asset_create = parser::parseValue<bool>(params[5]);
      auto create_domain = parser::parseValue<bool>(params[6]);
      auto roles = parser::parseValue<bool>(params[7]);
      auto create_account = parser::parseValue<bool>(params[8]);

      if (not(read_self and edit_self and read_all and transfer_receive
              and asset_create and create_domain and roles
              and create_account)) {
        std::cout << "Wrong format for permission" << std::endl;
        return nullptr;
      }

      std::unordered_set<RolePermission> perms;
      const auto add = [&perms](std::initializer_list<RolePermission> list) {
        perms.insert(list.begin(), list.end());
      };

      if (read_self.value()) {
        add({RolePermission::can_get_my_account,
             RolePermission::can_get_my_signatories,
             RolePermission::can_get_my_acc_ast,
             RolePermission::can_get_my_acc_detail,
             RolePermission::can_get_my_acc_txs,
             RolePermission::can_get_my_acc_ast_txs,
             RolePermission::can_get_my_txs,
             RolePermission::can_get_my_engine_receipts});
      }
      if (edit_self.value()) {
        add({RolePermission::can_set_quorum,
             RolePermission::can_add_signatory,
             RolePermission::can_remove_signatory,
             RolePermission::can_grant_can_set_my_quorum,
             RolePermission::can_grant_can_add_my_signatory,
             RolePermission::can_grant_can_remove_my_signatory,
             RolePermission::can_grant_can_transfer_my_assets,
             RolePermission::can_grant_can_set_my_account_detail});
      }
      if (read_all.value()) {
        add({RolePermission::can_get_all_accounts,
             RolePermission::can_get_all_signatories,
             RolePermission::can_get_all_acc_ast,
             RolePermission::can_get_all_acc_detail,
             RolePermission::can_get_all_acc_txs,
             RolePermission::can_get_all_acc_ast_txs,
             RolePermission::can_get_all_txs,
             RolePermission::can_get_roles,
             RolePermission::can_read_assets,
             RolePermission::can_get_blocks,
             RolePermission::can_get_all_engine_receipts});
      }
      if (transfer_receive.value()) {
        add({RolePermission::can_transfer, RolePermission::can_receive});
      }
      if (asset_create.value()) {
        add({RolePermission::can_create_asset,
             RolePermission::can_add_asset_qty});
      }
      if (create_domain.value()) {
        add({RolePermission::can_create_domain});
      }
      if (roles.value()) {
        add({RolePermission::can_create_role,
             RolePermission::can_append_role});
      }
      if (create_account.value()) {
        add({RolePermission::can_create_account});
      }

      return makeApplier([role, perms](iroha_lib::Tx &tx) {
        tx.createRole(role, perms);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseAppendRole(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto role = params[1];
      return makeApplier([account_id, role](iroha_lib::Tx &tx) {
        tx.appendRole(account_id, role);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseDetachRole(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto role = params[1];
      return makeApplier([account_id, role](iroha_lib::Tx &tx) {
        tx.detachRole(account_id, role);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseGrantPermission(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto permission = params[1];
      auto grantable = parseGrantablePermission(permission);
      if (not grantable) {
        std::cout << "Unknown permission '" << permission
                  << "'. Accepted permissions:";
        for (const auto &accepted : grantablePermissions()) {
          std::cout << ' ' << accepted.first;
        }
        std::cout << std::endl;
        return nullptr;
      }
      return makeApplier([account_id, permission = *grantable](
                             iroha_lib::Tx &tx) {
        tx.grantPermission(account_id, permission);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseRevokePermission(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto permission = params[1];
      auto grantable = parseGrantablePermission(permission);
      if (not grantable) {
        std::cout << "Unknown permission '" << permission
                  << "'. Accepted permissions:";
        for (const auto &accepted : grantablePermissions()) {
          std::cout << ' ' << accepted.first;
        }
        std::cout << std::endl;
        return nullptr;
      }
      return makeApplier([account_id, permission = *grantable](
                             iroha_lib::Tx &tx) {
        tx.revokePermission(account_id, permission);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseAddAssetQuantity(
        std::vector<std::string> params) {
      auto asset_id = params[0];
      auto amount = params[1];
      auto description = params[2];
      return makeApplier([asset_id, amount, description](iroha_lib::Tx &tx) {
        tx.addAssetQuantity(asset_id, amount, description);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseAddPeer(std::vector<std::string> params) {
      auto address = params[0];
      auto key = params[1];
      return makeApplier([address, key](iroha_lib::Tx &tx) {
        tx.addPeer(address, key);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseAddSignatory(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto key = params[1];
      return makeApplier([account_id, key](iroha_lib::Tx &tx) {
        tx.addSignatory(account_id, key);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseCreateAccount(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto domain_id = params[1];
      auto key = params[2];
      return makeApplier([account_id, domain_id, key](iroha_lib::Tx &tx) {
        tx.createAccount(account_id, domain_id, key);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseCreateDomain(
        std::vector<std::string> params) {
      auto domain_id = params[0];
      auto user_default_role = params[1];
      return makeApplier([domain_id, user_default_role](iroha_lib::Tx &tx) {
        tx.createDomain(domain_id, user_default_role);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseCreateAsset(
        std::vector<std::string> params) {
      auto asset_name = params[0];
      auto domain_id = params[1];
      auto val = parser::parseValue<uint32_t>(params[2]);
      if (not val) {
        std::cout << "Wrong format for precision" << std::endl;
        return nullptr;
      }
      return makeApplier([asset_name, domain_id, precision = val.value()](
                             iroha_lib::Tx &tx) {
        tx.createAsset(asset_name, domain_id, precision);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseRemoveSignatory(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto key = params[1];
      return makeApplier([account_id, key](iroha_lib::Tx &tx) {
        tx.removeSignatory(account_id, key);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseSetQuorum(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto quorum = parser::parseValue<uint64_t>(params[1]);
      if (not quorum) {
        std::cout << "Wrong format for quorum" << std::endl;
        return nullptr;
      }
      return makeApplier([account_id, quorum = quorum.value()](
                             iroha_lib::Tx &tx) {
        tx.setAccountQuorum(account_id,
                            static_cast<uint32_t>(quorum));
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseSubtractAssetQuantity(
        std::vector<std::string> params) {
      auto asset_id = params[0];
      auto amount = params[1];
      auto description = params[2];
      return makeApplier([asset_id, amount, description](iroha_lib::Tx &tx) {
        tx.subtractAssetQuantity(asset_id, amount, description);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseTransferAsset(
        std::vector<std::string> params) {
      auto src_account_id = params[0];
      auto dest_account_id = params[1];
      auto asset_id = params[2];
      auto amount = params[3];
      return makeApplier([src_account_id, dest_account_id, asset_id, amount](
                             iroha_lib::Tx &tx) {
        tx.transferAsset(
            src_account_id, dest_account_id, asset_id, "", amount);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseSetAccountDetail(
        std::vector<std::string> params) {
      auto account_id = params[0];
      auto key = params[1];
      auto value = params[2];
      return makeApplier([account_id, key, value](iroha_lib::Tx &tx) {
        tx.setAccountDetail(account_id, key, value);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseDeployContract(
        std::vector<std::string> params) {
      std::string sol_file = params[0];
      std::filesystem::path pasted_file;
      if (sol_file == "paste" || sol_file == "-") {
        const auto source = readPastedSource();
        if (source.empty()) {
          std::cout << "Empty source code" << std::endl;
          return nullptr;
        }
        pasted_file = tempFilePath(".sol");
        {
          std::ofstream out(pasted_file, std::ios::binary);
          if (!out) {
            std::cout << "Cannot create temporary file" << std::endl;
            return nullptr;
          }
          out << source;
        }
        sol_file = pasted_file.string();
      } else {
        std::error_code ec;
        if (!std::filesystem::exists(sol_file, ec)) {
          std::cout << "File '" << sol_file << "' does not exist"
                    << std::endl;
          return nullptr;
        }
      }

      const auto solc = findSolcBinary();
      if (solc.empty()) {
        std::cout << "solc not found. Install solc or py-solc-x "
                     "(binaries under ~/.solcx) and retry."
                  << std::endl;
        if (!pasted_file.empty()) {
          std::error_code ec;
          std::filesystem::remove(pasted_file, ec);
        }
        return nullptr;
      }

      auto json = compileSolidity(solc, sol_file);
      if (!pasted_file.empty()) {
        std::error_code ec;
        std::filesystem::remove(pasted_file, ec);
      }
      if (!json.has_value()) {
        std::cout << json.error() << std::endl;
        return nullptr;
      }

      auto contracts = extractContracts(json.value());
      if (!contracts.has_value()) {
        std::cout << contracts.error() << std::endl;
        return nullptr;
      }

      auto &list = contracts.value();
      std::string selected_key;
      std::string bytecode;
      if (list.size() == 1) {
        selected_key = list[0].first;
        bytecode = list[0].second;
        std::cout << "Compiled contract: " << selected_key << std::endl;
      } else {
        std::cout << "Multiple contracts found:" << std::endl;
        for (size_t i = 0; i < list.size(); ++i) {
          const auto colon = list[i].first.rfind(':');
          std::cout << "  " << (i + 1) << ". "
                    << (colon == std::string::npos
                            ? list[i].first
                            : list[i].first.substr(colon + 1))
                    << "  (" << list[i].first << ")" << std::endl;
        }
        auto choice = promptString("Enter contract number or name> ");
        if (!choice) {
          return nullptr;
        }
        const std::string input = *choice;
        bool matched = false;
        for (size_t i = 0; i < list.size(); ++i) {
          const auto colon = list[i].first.rfind(':');
          const std::string short_name =
              colon == std::string::npos ? list[i].first
                                         : list[i].first.substr(colon + 1);
          if (input == std::to_string(i + 1) || input == list[i].first ||
              input == short_name) {
            selected_key = list[i].first;
            bytecode = list[i].second;
            matched = true;
            break;
          }
        }
        if (!matched) {
          std::cout << "Unknown contract '" << input << "'" << std::endl;
          return nullptr;
        }
      }

      std::cout << "Contract '" << selected_key << "' compiled: "
                << bytecode.size() / 2 << " bytes of bytecode" << std::endl;
      std::cout << "After the transaction is committed, query "
                   "get_eng_receipts <tx_hash> for the contract address."
                << std::endl;
      return makeApplier([bytecode, caller = creator_](iroha_lib::Tx &tx) {
        tx.callEngine(caller, std::nullopt, bytecode);
      });
    }

    std::shared_ptr<TxCommandApplier>
    InteractiveTransactionCli::parseCallContract(
        std::vector<std::string> params) {
      auto callee = stripHexPrefix(params[0]);
      auto input = stripHexPrefix(params[1]);
      if (!isHexString(callee) || callee.size() != 40) {
        std::cout << "Contract address must be a 20-byte hex string"
                  << std::endl;
        return nullptr;
      }
      if (!input.empty() && !isHexString(input)) {
        std::cout << "Call data must be a hex string" << std::endl;
        return nullptr;
      }
      return makeApplier([callee, input, caller = creator_](
                             iroha_lib::Tx &tx) {
        tx.callEngine(caller, callee, input);
      });
    }

    // --------- Result parsers -------------

    bool InteractiveTransactionCli::parseResult(std::string line) {
      // Find in result handler map
      auto res =
          handleParse<bool>(this, line, result_handlers_, result_params_map);
      return res.get_value_or(true);
    }

    iroha::protocol::Transaction
    InteractiveTransactionCli::buildTransaction() {
      iroha_lib::Tx tx(creator_, keypair_, iroha::time::now(), 1);
      for (const auto &applier : commands_) {
        (*applier)(tx);
      }
      return tx.signAndAddSignature();
    }

    bool InteractiveTransactionCli::parseSendToIroha(
        std::vector<std::string> params) {
      auto address = parseIrohaPeerParams(
          std::move(params), default_peer_ip_, default_port_);
      if (not address) {
        return true;
      }

      // Forming a transaction
      auto tx = buildTransaction();
      // clear commands so that we can start creating new tx
      commands_.clear();

      GrpcResponseHandler response_handler(response_handler_log_manager_);
      response_handler.handle(CliClient(address.value().first,
                                        address.value().second,
                                        tls_)
                                  .sendTx(tx));

      printTxHash(tx);
      printEnd();
      // Stop parsing
      return false;
    }

    bool InteractiveTransactionCli::parseSaveFile(
        std::vector<std::string> params) {
      // Forming a transaction
      auto tx = buildTransaction();

      // Serialize the signed protobuf transaction directly to JSON
      // BEFORE opening the destination file (ofstream truncates it) and
      // before clearing the command queue - a failed conversion must not
      // destroy either. The proto JSON mapping preserves the exact
      // signed payload (the legacy model converters can reorder role
      // permissions or drop fields), and the round-trip check rejects
      // any representation that would not verify the signature.
      auto json_string = serializeSignedProtoToJson(tx);
      if (iroha::expected::hasError(json_string)) {
        std::cout << json_string.assumeError() << std::endl;
        return true;
      }

      auto path = params[0];
      std::ofstream output_file(path);
      if (not output_file) {
        std::cout << "Wrong path" << std::endl;
        // Continue parsing
        return true;
      }

      output_file << json_string.assumeValue();

      // clear commands so that we can start creating new tx
      commands_.clear();

      std::cout << "Successfully saved!" << std::endl;
      printEnd();
      // Stop parsing
      return false;
    }

    bool InteractiveTransactionCli::parseGoBack(
        std::vector<std::string> params) {
      current_context_ = MAIN;
      // Remove all old commands
      commands_.clear();
      printEnd();
      printMenu("Forming a new transaction. Choose command to add: ",
                commands_menu_);
      // Continue parsing
      return true;
    }

    bool InteractiveTransactionCli::parseAddCommand(
        std::vector<std::string> params) {
      current_context_ = MAIN;
      printEnd();
      printMenu("Choose command to add: ", commands_menu_);
      // Continue parsing
      return true;
    }

    void InteractiveTransactionCli::printTxHash(
        const iroha::protocol::Transaction &tx) {
      std::cout
          << "Congratulation, your transaction was accepted for processing."
          << std::endl;
      std::cout << "Its hash is " << iroha::hash(tx).to_hexstring()
                << std::endl;
    }

  }  // namespace interactive
}  // namespace iroha_cli
