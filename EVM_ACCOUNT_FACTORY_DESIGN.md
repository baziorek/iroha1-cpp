# Smart-contract account registration for Iroha 1 (evmone)

Design document — **not implemented yet**. Goal: replace the Watrawa
Flask-based account provisioning flow with an on-chain registration
desk, keeping the same permission model.

Status: draft for review. Related: `feat/evmone-engine` (PR #50),
`feat/cli-json-mode` (PR #51).

## 1. Background — how account creation works today (watrawawa)

Source: `watrawawa/src/flask/app.py`, `watrawawa/src/irohaUtils/accounts.py`,
`watrawawa/src/iroha_common.py`.

### Phase 1 — request (off-chain, no blockchain)

1. User submits web form (username, email, name, surname).
2. Server writes `requests/created/<sha256(username)>` + emails a
   confirm link.
3. User clicks confirm → file moves to `requests/pending/` + email to
   admin with accept link.

### Phase 2 — admin acceptance (`GET /accept/<hash>`)

Admin clicks the link (Flask session auth = the "signature"), then
`create_user_account()` runs a fixed sequence of Iroha transactions,
all signed by the **admin** key except where noted:

| # | Command | Signer | Purpose |
|---|---------|--------|---------|
| 1 | `CreateDomain` | admin | once per domain, idempotent |
| 2 | `CreateAccount(name, domain, pubkey)` | admin | creates user account; **server generates the keypair and emails the private key** |
| 3 | `GrantPermission(can_add_my_signatory)` | **new account** | lets admin manage signatories on the user account |
| 4 | `GrantPermission(can_remove_my_signatory)` | **new account** | same |
| 5 | `AppendRole(contract_signer_all)` | admin | product role |
| 6 | `SetAccountDetail(creation_time)` | admin | metadata |
| 7 | `SetAccountDetail(email)` | admin | metadata |
| 8 | per meter: `AddSignatory(user_pubkey)` on meter account | admin | links user key to meter account |
| 9 | per meter: `SetAccountDetail(meters list)` on user account | admin | meter assignments |

Key trick today: **admin generates the user's keypair server-side** and
delivers the private key by email. User never generates a key.

## 2. Target design

Contract = on-chain "registration desk". Two phases mirror today's
flow; the admin's `callEngine` transaction is the acceptance signature.

```
User ──requestRegistration──▶ Contract ──pending──▶ Admin reviews
                                                       │
Admin ──finalizeRegistration(data)──▶ Contract ──native calls──▶ Iroha state
              (admin's callEngine tx signature = approval)
```

### 2.1 Why no Iroha C++ changes are needed

The evmone native contract already exposes every required function —
verified in `iroha_native.cpp` dispatch table:

`createAccount(string,string,string)`, `createDomain(string,string)`,
`appendRole(string,string)`, `setAccountDetail(string,string,string)`,
`addSignatory(string,string)`, `grantPermission(string,string)`,
`compareAndSetAccountDetail(...)`, `createRole`, `getAccount`, …

Every native call executes the underlying Iroha command with
`caller_account_id` = the Iroha account that signed the `CallEngine`
transaction (`NativeContext::caller_account_id`, set in
`EvmOneVmCaller`). So **all commands issued by the contract run with
the admin's permissions** — exactly like today's admin-signed txs.

Requirements (config, not code):

- admin account has `can_call_engine` permission
- admin has the command permissions the contract will use:
  `can_create_account`, `can_create_domain`, `can_append_role`,
  `can_set_account_detail` (and `can_set_my_account_detail` where
  applicable), `can_add_signatory`/`can_remove_signatory` for the
  meter-linking steps.

### 2.2 Contract API (Solidity sketch)

```solidity
interface IrohaNative {
    function createAccount(string account_name, string domain_id,
                           string public_key) external returns (bool);
    function createDomain(string domain_id, string default_role) external returns (bool);
    function appendRole(string account_id, string role_name) external returns (bool);
    function setAccountDetail(string account_id, string key, string value) external returns (bool);
    function addSignatory(string account_id, string public_key) external returns (bool);
    function removeSignatory(string account_id, string public_key) external returns (bool);
    // ... grantPermission, compareAndSetAccountDetail, queries ...
}

contract RegistrationDesk {
    IrohaNative constant NATIVE = IrohaNative(0xA6Abc17819738299B3B2c1CE46d55c74f04E290C);
    address constant ADMIN = /* addressFromName("admin@test") */;

    struct Request {
        bytes32 usernameHash;   // keccak256(username)
        string  username;
        string  domain;
        bytes   clientPubKey;   // ed25519 pubkey, generated CLIENT-side
        string  emailHash;      // optional, for admin display only
        uint64  createdAt;
        bool    finalized;
    }

    Request[] public requests;
    mapping(bytes32 => uint256) public requestIndexByHash;

    // ---- Phase 1: permissionless ----
    function requestRegistration(
        string calldata username,
        string calldata domain,
        bytes calldata clientPubKey,
        string calldata emailHash
    ) external returns (uint256 requestId);
    // only writes contract storage (SSTORE) + emits event.
    // performs ZERO Iroha commands → safe for anyone to call.

    // ---- Phase 2: admin only ----
    function finalizeRegistration(
        uint256 requestId,
        string calldata username,     // admin re-passes the data he saw
        string calldata domain,
        bytes calldata clientPubKey,
        string calldata emailHash,
        string calldata tempPubKey,   // backend-generated, see §3.3
        string[] calldata meterAccounts // optional meter linking
    ) external returns (bool);
    // require(msg.sender == ADMIN)
    // require(keccak(args) == requests[requestId].hash)  // binds approval to a real request
    // then native calls, executed as admin:
    //   createDomain (idempotent — ignore "exists" error)
    //   createAccount(username, domain, tempPubKey)
    //   appendRole(accountFullName, "contract_signer_all")
    //   setAccountDetail(accountFullName, "creation_time", ...)
    //   setAccountDetail(accountFullName, "email_hash", emailHash)
    //   per meter: addSignatory(meter, clientPubKey) + setAccountDetail(...)
}
```

### 2.3 How "admin sees everything" is enforced

- `finalizeRegistration` takes the registration data **as calldata
  arguments** — the admin literally sees username/domain/pubkey/etc. in
  the transaction he signs (same trust level as today's email link).
- The contract requires `keccak256(canonical(args)) == stored request
  hash`, so the admin cannot approve data that was never requested, and
  nobody else can submit a `finalize` (msg.sender check).
- Events: `RegistrationRequested(id, usernameHash, domain)` on phase 1,
  `RegistrationFinalized(id, accountFullName)` on phase 2 — the
  canonical audit trail (also visible via `getEngineReceipts`).

### 2.4 Reading pending requests

`requests` is public → any client can iterate. For convenience add a
view `getPendingRequests() returns (...)`. Admin can also fetch via a
read-only `callEngine` (receipts carry `result_data`), or simply watch
the `RegistrationRequested` events.

## 3. The key-management problem (the interesting part)

### 3.1 Client-side keys (decided)

The client's ed25519 keypair is generated **on the client**. The
contract never sees a private key — only the public key in
`requestRegistration`. This is strictly better than today (server-side
keygen + email delivery).

### 3.2 Why the permission grant can't happen inside the contract

Today's step 3–4 (`GrantPermission` ×2) is signed by the **new
account**. Inside `callEngine`, every native command executes as
`caller_account_id` = admin — there is no way for EVM code to produce
a signature "as" the new account. The grant therefore cannot be part
of `finalizeRegistration`.

### 3.3 Temp-key provisioner (recommended — preserves today's model 1:1)

```
1. User → requestRegistration(username, domain, CLIENT_pubkey, emailHash)
2. Admin reviews pending list → finalizeRegistration(...same data...,
   tempPubKey=<generated by provisioner>, meterAccounts=[...])
   └─ contract creates account with TEMP_pubkey (not the client's!)
3. Provisioner (off-chain service holding temp_priv):
     tx GrantPermission(can_add_my_signatory → admin)
     tx GrantPermission(can_remove_my_signatory → admin)
     — both signed by TEMP key, plain Iroha txs, no contract involved
4. Admin (now permitted on that account):
     AddSignatory(account, CLIENT_pubkey)
     RemoveSignatory(account, TEMP_pubkey)
   — can be plain admin txs or further contract calls
```

End state: account has **only the client's key**; admin retains
signatory-management rights — identical to today's outcome.

The provisioner is ~50 lines: generate ed25519 keypair, build/sign/send
two GrantPermission txs, then trigger step 4 (or admin does it from
CLI). It can be a cron, a small service, or a manual script — it never
touches user data beyond the pubkey already on-chain.

### 3.4 Simpler alternative (if admin signatory rights aren't needed)

`createAccount(username, domain, CLIENT_pubkey)` directly in
`finalizeRegistration`; skip grants entirely. Users manage their own
signatories; admin loses per-account signatory management (could be
regained via a custom role, at the cost of broader permissions).
Fewer moving parts, weaker admin control. **Decision needed.**

## 4. Security considerations

- **Permissionless phase 1 is safe**: it only writes contract storage.
  Spam registrations cost gas (callEngine has gas=1M — consider adding
  a per-address rate limit or a small bond later).
- **Admin key compromise** = today’s status quo (admin could already
  create accounts). The contract does not widen the blast radius:
  it can only do what admin's Iroha permissions allow.
- **Temp private keys** exist only in provisioner memory/disk between
  steps 2–4; window is seconds. Never logged, never emailed.
- **Replay/idempotency**: `createAccount` fails if account exists —
  contract should catch/ignore or the whole finalize reverts. Consider
  `requestIndexByHash` + `finalized` flag to prevent double-finalize.
- **Domain handling**: `createDomain` errors when domain exists —
  native call returns revert; contract should tolerate (try/catch
  around the native call, since DELEGATECALL revert bubbles).
- **Pubkey validation**: client supplies hex pubkey — validate length
  (hexstringToArray expects proper format) before storing.

## 5. Transaction history for contract-executed commands

Question raised: `transferAsset` as a plain command is fully queryable
(`GetAccountTransactions`, `GetAccountAssetTransactions`,
`GetTransferTx`-style queries). What about `transferAsset` invoked
*natively inside a contract*?

### Answer: state is identical, history is not tx-indexed

```
tx #N: CallEngine { caller, callee=contract, input=... }
  └─ inside VM: DELEGATECALL → native.transferAsset(...)
       └─ CommandExecutor runs TransferAsset AS caller
```

- `GetAccountTransactions` / `GetAccountAssetTransactions` see only
  the **outer CallEngine tx**. The inner `TransferAsset` is not a
  transaction — no own tx hash, not in the tx index.
- Balances (`getAssetBalance`, `getAccountAssets`) are correct — the
  native call really moves assets in WSV.

### What remains queryable

| Level | What it gives | How |
|-------|---------------|-----|
| Coarse | "account X called contract Y in tx H" | `GetAccountTransactions` |
| Detailed | per-command results + EVM logs of inner commands | `getEngineReceipts(H)` (already implemented, incl. CLI handler) |
| Event history | `Transfer(from,to,asset,amount)` events in receipt logs | contract emits events; parse `getEngineReceipts` logs |

### Options if Watra needs indexed transfer history (energy settlement!)

1. **Contract emits standard events** + off-chain indexer — cleanest,
   Ethereum-standard; fits their existing DB/mail pipeline anyway.
2. **New query type** `GetEngineAssetTransactions` scanning receipts
   instead of txs — real work in `irohad` query layer.
3. **Convention**: one CallEngine tx per operation → `GetAccountTransactions`
   gives chronology, but still no per-transfer detail.

Recommendation for Watra: events + indexer.

## 6. Open questions

- [ ] Does admin need per-account `can_add/remove_my_signatory` at all
      in the new product, or is a role enough? (decides §3.3 vs §3.4)
- [ ] Meter linking in `finalizeRegistration` args vs separate flow —
      meters are known at request time in Watra (INITIAL_METERS), but
      the list may change; keep it a parameter.
- [ ] Should `requestRegistration` require a small `wtr` deposit to
      deter spam?
- [ ] Email/PII: store only a hash on-chain; PII stays off-chain as today.
- [ ] Multi-sig admin? (Iroha supports multi-sig accounts — admin could
      be a multisig account; `msg.sender` check still works since the
      EVM caller address derives from the account id.)

## 7. Implementation checklist (when approved)

1. Solidity contract `RegistrationDesk.sol` (+ interface for native
   contract at `0xA6Abc17819738299B3B2c1CE46d55c74f04E290C`).
2. Deploy via `callEngine` (type=kDeploy or input=bytecode) from admin.
3. Wire `ADMIN` constant — `msg.sender` in the contract equals
   `addressFromName(admin_account_id)` = **last 20 bytes of
   `keccak256("admin@test")`** (`evm_account_state.cpp:107`). Compute it
   off-chain and hardcode; document the derivation in the contract.
4. CLI: `--callEngine --caller=admin@test --callee=<contract> --input=<calldata>`
   already works (feat/cli-json-mode) — enough for admin operations.
5. Provisioner script (Python, reusing watrawawa `IrohaHandler`):
   temp keygen + 2 GrantPermission txs + optional AddSignatory/
   RemoveSignatory txs.
6. Tests: end-to-end on single-node irohad — request (any account),
   finalize (admin), verify account exists via `getAccount` query,
   negative tests (non-admin finalize, tampered args, double finalize).

## 8. AgreementDesk — on-chain contracts replacing the MST hack

WatraLedger's "umowy" (agreements) are today an Iroha account
(`contract_id@contracts`) + **6 transactions in an atomic batch**
juggling signatures and permissions between both parties' accounts
(`irohaUtils/contracts.py::send_proposed_contract`). Pending-agreement
lists are reconstructed by scanning the pending-transaction pool for
batches with characteristic commands — fragile by design (see the
`force_sending_multiple_txs_at_once` / signature-removal hacks).

### Proposal: `AgreementDesk` EVM contract — again zero Iroha changes

```solidity
struct Proposal {
    bytes32 contentHash;          // keccak256(contract text)
    address proposer;             // addressFromName(account_id)
    address[] signers;            // arbitrary N-party signer set
    mapping(address => Vote) votes;
    uint64  expiresAt;
    Status  status;               // Pending / Accepted / Rejected / Expired
}

function proposeContract(string name, bytes content, address[] signers, uint64 ttl)
function signContract(uint256 id, bool accept)      // msg.sender must be a designated signer
function getContract(uint256 id) view
function getPendingFor(address who) view            // real state, not pending-pool scan
```

Gains vs the MST hack:

| Today (MST hack) | AgreementDesk |
|---|---|
| agreement = dummy account + 6-tx batch | 1 `proposeContract` tx |
| "sign" = batch signature manipulation | `signContract(id, accept)` — plain call, `msg.sender` check |
| pending list = scan pending tx pool | `getPendingFor(addr)` — real contract state |
| content in account details (extra txs + grants) | hash in storage + **content in event logs** |
| quorum via signature tricks | explicit votes mapping, N-party support (MST couldn't) |

### Practical constraint: gas

`callEngine` currently runs with **gas = 1M** (`EvmOneVmCaller`). Full
contract text in SSTORE (~20k gas/slot cold) does NOT fit for
multi-KB agreements. Recommended pattern:

- **`keccak256(content)` in storage** (cheap, committed)
- **full content in the `ContractProposed` event log data** (~8
  gas/byte; 4KB ≈ 32k gas — fits easily); content is immutable in the
  tx receipt, retrievable via `getEngineReceipts`
- alternative: raise the gas limit in `EvmOneVmCaller` (one line), or
  store content via native `setAccountDetail` on a vault account
  (needs permissions, couples contract to an account)

History/indexing: same story as §5 — receipts + events; an off-chain
indexer gives "my agreements" lists.

## 9. Could this have been done with Burrow?

**Architecturally yes, practically no.** The `CallEngine` + native
contract at `0xA6Ab…290C` design predates evmone — Burrow's Go
`vmCaller` implemented the *same* native ABI (it is where
`iroha_native.cpp`'s function set was ported from). So these designs
were not blocked by the engine choice.

What evmone actually changes:

- **EVM coverage**: evmone 0.9.1 implements the frontier→Shanghai
  opcode set correctly (LOG opcodes for events, DELEGATECALL,
  CREATE2, modern gas accounting). Burrow's EVM was older/partial —
  complex contracts (mappings, events, delegatecall chains) were
  risky territory.
- **Correctness we control**: journaling, storage, receipts/logs are
  our code — the Burrow path had the C++↔Go FFI string-truncation bug
  we hit (NUL bytes) and generally less test coverage.
- **No Go toolchain**: Burrow required building/vendoring a Go project
  inside a C++ build; evmone is a plain static lib.
- **Testability**: `engine_call_test` etc. run natively; debugging a
  Burrow failure meant crossing the FFI boundary.

So: the *designs* were possible before; evmone makes them **safe to
actually ship** — full opcode support, real gas, receipts with logs,
and a codebase we can fix ourselves.
