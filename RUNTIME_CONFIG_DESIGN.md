# Runtime-configurable network parameters (Iroha 1)

Design document — **phase 1 implemented** (see §6 status notes).
Upstream references: issue #1837 ("Configuration in blockstore", open),
#1202 (Iroha 2 solved this via on-chain `SetParameter`/`NewParameter`
ISIs — the model we copy), #1079 (closed precursor: consensus params
consistency).

Goal: change network/consensus tuning parameters **without restarting
the network** — today every change means editing `iroha.conf` on every
node and restarting all of them.

## 1. Parameter inventory (`IrohadConfig`, `iroha_conf_loader.hpp`)

### Consensus/network-critical (the target of this feature)

| Param | Consumer today | Live-change risk |
|-------|---------------|------------------|
| `vote_delay` | `consensus_init.cpp` → `createTimer(vote_delay)` — YAC vote timer | low — per-round timeout |
| `proposal_creation_timeout` | `on_demand_ordering_init.cpp` | low — per-round timeout |
| `max_round_delay_ms` | ordering/consensus delays | low — timeout |
| `stale_stream_max_rounds` | ordering | low — threshold per round |
| `max_proposal_size` | ordering init (proposal packing) + validation | medium — must apply consistently; OK with next-block semantics |
| `max_past_created_hours` | block time validation (`application.cpp:279-285`) | **high** — divergent values = nodes reject each other's blocks; phase 2 only |
| `mst_expiration_time` | `application.cpp:756` → batches cache TTL | medium — cache expiry, next-block semantics OK |
| `mst_support` | feature flag | high — phase 2 |
| `max_proposal_pack`, `syncing_mode` | ordering | evaluate per-param |

### Node-local (NOT this feature — different mechanism later)

ports, db, TLS, metrics, healthcheck_port, logger verbosity, crypto,
utility_service — per-node, no consensus consistency needed.

### Already runtime-managed

Peer list — `AddPeer`/`RemovePeer` commands update WSV, and
`LedgerState::ledger_peers` is re-read **every committed block**
(`storage_base.cpp` ~line 200). Proof the live-update pattern exists.

## 2. Key architectural finding

`iroha::LedgerState` (`ametsuchi/ledger_state.hpp`) is rebuilt on
every block commit: peers + syncing peers + top block info are queried
fresh from WSV and handed to ordering/consensus via
`round_switch.ledger_state` (`application.cpp:1072,1233`).

**This is the hook.** Consensus/ordering components already consume
per-round state instead of ctor-captured values for peers. We extend
the same struct with network parameters.

## 3. Design

### 3.1 On-chain storage — zero schema/command changes

Store parameters as **account details on a reserved account**,
`config@test` (see `iroha::kNetworkConfigAccountId`):

```
SetAccountDetail(account_id="config@test", key="network_vote_delay", value="3000")
```

- Reuses existing `SetAccountDetail`/`GetAccountDetail` — **works
  through today's CLI immediately**, no proto/model changes
- Stringly-typed but whitelisted + validated at read time
- `iroha.conf` values become **defaults**; chain values are overrides.
  Missing/invalid chain value → fall back to config-file value.

Alternative considered (rejected for phase 1): dedicated
`SetNetworkParameter` command + WSV table — proper typing but requires
proto changes, model converters, CLI, python lib, and a DB schema
migration. Can be a phase-2 upgrade if the account-details hack
proves limiting.

### 3.2 Read path

1. Extend `iroha::LedgerState` with `NetworkParameters params`
   (struct of `boost::optional<uint32_t>` per tunable).
2. In `storage_base.cpp` commit path (next to `getPeers` calls), query
   account details of the config account via `WsvQuery` and parse the
   whitelisted `network_*` keys.
3. Ordering/consensus components switch from ctor-captured values to
   reading `ledger_state->params` **per round** — same pattern as
   `ledger_peers`.

### 3.3 Effective-time semantics

Params take effect **from the next committed block** — `LedgerState`
is built post-commit, so all nodes apply a change at the same height.
This is the critical safety property: no divergence window (unlike
Iroha 2's mid-block ISI application, which needed extra care).

### 3.4 Whitelist & validation

- Only whitelisted keys parsed; unknown `network_*` keys ignored
- Values validated (range checks per param) at read; invalid →
  fallback to config default + warn log
- `SetAccountDetail` requires `can_set_my_account_detail` on the
  config account → permission model already exists; recommend a
  dedicated role `network_admin` holding only that permission on the
  config account

## 4. Phasing

**Phase 1 (this feature)** — low/medium-risk params, per-round reads:
`vote_delay`, `proposal_creation_timeout`, `max_round_delay_ms`,
`stale_stream_max_rounds`, `max_proposal_size`, `mst_expiration_time`,
`max_proposal_pack`.

**Phase 2 (later)** — `max_past_created_hours`, `mst_support`,
`syncing_mode`: need epoch/gating semantics and divergence analysis.

**Phase 3 (maybe never)** — node-local params via admin RPC (separate
feature; verbosity is the easy win there).

## 5. Decisions (approved)

- [x] Config account: **`config@test`** — works immediately, no genesis
      changes. Account id may later become configurable via
      `network_config_account` if needed.
- [x] Key format: **`network_<param>`** (underscores, not dots) —
      `SetAccountDetail`'s `DetailKey` validator only allows
      `[A-Za-z0-9_]`; discovered during live verification.
- [x] Live-verified on single-node RocksDB: `setAccountDetail
      config@test network_proposal_creation_timeout 10000` committed in
      block N → `RequestProposal` server wait switched from 3000 ms to
      exactly 10000 ms from the next round, no restart.
- [x] Phase 1 scope: **all listed params** — `vote_delay`,
      `proposal_creation_timeout`, `max_round_delay_ms`,
      `stale_stream_max_rounds`, `max_proposal_size`,
      `mst_expiration_time`, `max_proposal_pack`.
- [x] Permissions: dedicated role **`network_admin`** appended to
      `admin@test` **on the `config@test` account** via
      `GrantPermission` (setup step, documented in docs; not code).
      Role needs `can_set_my_account_detail` (and
      `can_get_account_detail` for read-back verification).
- [x] `max_proposal_size` complication — resolved via option (a):
      `ValidatorsConfig::max_batch_size` is now `std::atomic<uint64_t>`
      and `Irohad::applyNetworkParameters` updates all three config
      instances whenever a new `LedgerState` arrives.
- [x] RocksDB vs Postgres — both covered: new virtual
      `WsvQuery::getAccountDetails(account_id)` (default `boost::none`)
      implemented for RocksDB (aggregate + JSON) and Postgres
      (`jsonb_each` over `account.data`); called in
      `storage_base.cpp` commit path and both `create()` paths.
- [x] `iroha_wsv_diff` — untouched; account details already diff
      generically.
- [x] Observability — deferred; parse failures are silent by design
      (fallback to defaults). A warn-log hook can be added later.
- [x] Implementation detail vs §3.2: instead of threading
      `LedgerState::network_parameters` through every round-switch
      call site, components hold a shared
      `iroha::LiveNetworkParameters` (RW-lock guard over
      `NetworkParameters`) that `Irohad::applyNetworkParameters`
      updates on each committed block / initial ledger state. Reads
      happen at point of use (timer invoke, proposal request, cache
      sweep), which gives the same next-block semantics with far less
      plumbing.

## 6. Implementation checklist — status

1. [x] `LedgerState` + `NetworkParameters` struct
       (`ametsuchi/network_parameters.hpp`, `ledger_state.hpp`)
2. [x] WSV query for config account details in commit path —
       `WsvQuery::getAccountDetails` (`wsv_query.hpp`,
       `rocksdb_wsv_query.cpp`, `postgres_wsv_query.cpp`;
       `storage_base.cpp`, `storage_impl.cpp`,
       `rocksdb_storage_impl.cpp`)
3. [x] Per-param consumer rewiring via shared
       `iroha::LiveNetworkParameters` + `Irohad::applyNetworkParameters`:
   - `TimerImpl::invokeAfterDelay` → `network_vote_delay`
     (`consensus/yac/impl/timer_impl.*`, `consensus_init.*`)
   - `OnDemandOsServerGrpc::RequestProposal` wait +
     `OnDemandOsClientGrpc(Factory)::getRequestDelay` →
     `network_proposal_creation_timeout` / `network_max_round_delay_ms`
   - `CommandServiceTransportGrpc` stale-stream limit →
     `network_stale_stream_max_rounds`
   - `OnDemandOrderingServiceImpl` transaction limit & proposal pack →
     `network_max_proposal_size` / `network_max_proposal_pack`
   - `BatchesCache` MST expiration sweep → `network_mst_expiration_time`
   - `ValidatorsConfig::max_batch_size` made `std::atomic`, updated in
     `applyNetworkParameters`
4. [x] Whitelist + parse/validate module
       (`ametsuchi/network_parameters.hpp` + `impl/network_parameters.cpp`)
5. [x] Docs: `docs/source/configure/index.rst` — "Runtime (on-chain)
       overrides" section
6. [x] Unit tests: `test/module/irohad/ametsuchi/network_parameters_test.cpp`
   (parse/whitelist/validation/alias/LiveNetworkParameters).
