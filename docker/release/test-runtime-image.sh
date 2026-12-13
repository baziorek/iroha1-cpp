#!/usr/bin/env bash
# Run against a local image only; no registry credentials, public ports or
# host ledger directories are needed.
set -euo pipefail
image=$1
keys=${2:-example}
cid=$(docker create -e KEY=node0 "$image")
trap 'docker rm -fv "$cid" >/dev/null' EXIT
for f in genesis.block node0.pub node0.priv; do
  docker cp "$keys/$f" "$cid:/opt/iroha_data/$f"
done
docker cp packaging/dist/single-node-config.json "$cid:/opt/iroha_data/config.docker"
docker start "$cid" >/dev/null
for ((i=0; i<60; ++i)); do
  if docker exec "$cid" /healthcheck.sh; then
    if docker exec "$cid" env IROHA_HEALTHCHECK_PORT=1 /healthcheck.sh; then
      echo "Readiness passed on an unreachable port" >&2
      exit 1
    fi
    exit 0
  fi
  [[ $(docker inspect -f '{{.State.Running}}' "$cid") == true ]] || break
  sleep 5
done
docker logs --tail 50 "$cid" >&2
exit 1
