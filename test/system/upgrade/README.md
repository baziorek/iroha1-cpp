# Iroha 1.6 daemon upgrade acceptance

This opt-in Linux test runs actual old and candidate `irohad` processes. It
does not use ITF, an installed PostgreSQL service, existing Iroha data, or
published host ports. Build with `TESTING=ON`. Use a candidate runtime image
compatible with the build's glibc, libstdc++ and any other dynamic libraries.
The host needs Bash, GNU coreutils, jq and Docker.

```sh
cmake --build build --target irohad iroha-cli upgrade_probe
docker pull hyperledger/iroha:1.6.0
docker pull ubuntu:26.04
docker pull postgres:16
test/system/upgrade/run.sh rocksdb build
test/system/upgrade/run.sh postgres build
test/system/upgrade/run.sh postgres-native build
test/system/upgrade/run.sh postgres build startup
test/system/upgrade/run.sh postgres build failed-commit
```

CI: run these as exit-code gates after the Linux Release build, not in the
default unit-test suite. Pin `OLD_IMAGE`, `POSTGRES_IMAGE` and `RUNTIME_IMAGE`
to approved image digests on the runner. The harness never pulls implicitly.
Containers and the internal network are identified by a per-run UUID; stores
and generated keys live in a new private subdirectory of the build directory.
The exit trap deletes those resources; retain stdout/stderr for evidence.

## What is compared

Four old nodes share a newly signed genesis, then commit a real transaction
at height 2. Each node is stopped. PostgreSQL with `block_store_path` rebuilds
its WSV from the old flat files; RocksDB rebuilds its WSV from the old RocksDB
block store. The first candidate start on those paths uses `--drop_state` but
**not** `--overwrite_ledger`, `--genesis_block` or a forced schema version.

**PostgreSQL-native blocks need a different procedure.** `--drop_state` drops
the entire working database: never apply it to the only copy of `blocks`.
The `postgres-native` case retains the old database, initializes an empty
candidate database offline at the *original* genesis (`--exit_after_init`),
then restores `pg_dump --data-only -t public.blocks` from the stopped old
node into the candidate's emptied blocks table in a single transaction.
Normal startup verifies genesis against that store and replays its suffix.
Old WSV tables are not imported. Always back up the entire ledger and check
restoration on a copy before upgrading. No scenario certifies mixed-version
consensus, a live database migration, Ursa, or VM compatibility.

The target's cold store stays offline at height 2 while **1,003** real
single-transaction blocks (one coin each) are committed. A disposable
standby using a **copy** of the target's stopped store keeps all four voting
slots available during backlog production. PostgreSQL uses a separate cloned
database. The standby must agree with the other three live peers at the target
and stop **before** the original store is restarted. Two instances with the
same key never run simultaneously. No transactions are submitted during catch-up.
During rejoin, a test relay forwards real quorum vote bundles rather than
single votes, pins the first requested loader source unavailable, and streams
subsequent requests from the actual alternative source(s). The joiner's log
must show block 3 applied after the failure *within the same synchronization
outcome*. A separate successful stream must start beyond the chunk boundary.
All peer, proxy and Torii communication stays on the private network.

The client uses signed `GetBlock` at the expected **last** height (and checks
the explicit height-overflow error at the next), hashes the protobuf block
payload, checks the exact `GetAccountAssets` balance, and verifies the
transaction hash and `COMMITTED` Torii status. It repeats after a clean
candidate restart without a genesis or drop flag, including the original old
transaction's status. Finally it saves the fourth peer's stopped state,
commits one more transaction with a standby, and restarts the saved peer at
this new idle tip with no relay, faults, or further transactions.

**Availability is a separate assertion.** Pass `three-of-four` as the third
argument to omit both standbys and require the remaining validators to produce
the backlog on their own. This is not a guaranteed liveness configuration:
in a local native-PostgreSQL run all three remained at height 2, round
`(3,1)`, voting two nil and one proposal. Three votes were needed to commit,
but the absent fourth vote could still have changed the outcome, preventing
a conclusive rejection. The run was stopped before catch-up. Do not count
the default cold-store recovery test as proof that any three-of-four split
will progress. Both modes retain all tip, status, fallback and restart checks.

## Targeted PostgreSQL cases

* `startup`: all voting peers are offline. While opening its top block the
  starting daemon receives exactly the original file bytes through a FIFO.
  The writer holds the read *after* the internal service is bound and *before*
  the initial round switch. A separate gRPC client sends three distinct,
  signed test-validator votes for height 3, first for nil and, on a fresh
  process start, for conflicting proposals. `EMPTY` / `REJECT` must reach the
  synchronizer while the barrier is held; a commit or catch-up is a failure.
  This controls vote timing; the conflicting proposals are fixture votes,
  not an observed spontaneous network partition.
* `failed-commit`: a deferred constraint trigger on one disposable peer
  raises **at commit**, after the flat block file was persisted. The harness
  checks the file at height 3 and SQL applied height 2 before disarming the
  fault. Without another submission or restart the peer must recover the
  correct height, hash, balance and transaction status.

## Local run receipt (Linux x86-64, 2026-12-13)

The old binary reported `1.6.0-3-gd92d2959` (image digest
`sha256:5b73be58afa45caee2025410b8cdd880b80be184035cb3f29c6795159f78205c`).
The local Release worktree binary, Burrow disabled, reported
`1.6.1-42-gc3a4f72830`; executable SHA-256:
`ce2cf67782a7b22c9fb4b8a6e334d7a1ecce589a923d69a517fce345d25a19bb`.
PostgreSQL was 16.16. These are sample results, not an upstream CI attestation;
new genesis keys and timestamps produce different hashes on each run.

| Backend | Equal source / caught-up / restarted hash at 1005 | Direct idle rejoin at 1006 (prefix) |
|---|---|---|
| PostgreSQL native | `aae0c94765501922fbb652a0e32cf18323701f5953d4548aac207082c82cf2a2` | `ddadd825ebde` |
| PostgreSQL flat files | `de943e248dff80ce46dfa66fb953769c82623c7193aa2abe97bb019a71e2582b` | `3302c54b8975` |
| RocksDB | `702b3996ca793ff295b3fbd88cbee844fe46cf8cd66694e2160bc796d92a5c93` | `510ae45ad4a6` |

All three checked the old height-2 transaction, compared the full hashes and
balances (`1004.00` / `1005.00`), obtained `COMMITTED` for the expected
hashes, and served blocks starting at 3 and 1004 after rejecting the first
source. On PostgreSQL the injected commit failure left file 3 / WSV 2;
the candidate recovered hash `2ea3e1ff0909…`, balance `2.00` and `COMMITTED`
at 3. Before the replay fix this test failed on repeated duplicate inserts
and balance `1.00`. The isolated `ReplayedBlockMustMatchPersistentBlock`
regression also rejected a conflicting block and an already-applied duplicate.
With the initial round switch held, nil and proposal rejection produced
`EMPTY` and `REJECT` respectively; both starts retained height 2, hash
`0290136cf95b…`, balance `1.00` and the old `COMMITTED` status.
An additional RocksDB `three-of-four` run, with **no** standby, reached
1005 (`5e775c830c02…`) through fallback and restarted at the same tip;
its subsequent direct idle rejoin reached 1006 (`41c6a66b8778…`).
