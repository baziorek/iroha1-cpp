#!/usr/bin/env bash
# Health probe for the Iroha runtime container.
#
# Contract (readiness): the node is healthy only when /healthcheck
# returns HTTP 200 AND the JSON body reports "status":true, i.e. the
# ordering gate keeps advancing rounds. While the node is starting the
# field is null/false and this probe fails — callers should treat that
# as "not ready", not "dead". A dead or unreachable endpoint also fails.
#
# IROHA_HEALTHCHECK_PORT overrides the default port 50508.
set -u

PORT="${IROHA_HEALTHCHECK_PORT:-50508}"

exec 3<>"/dev/tcp/127.0.0.1/${PORT}" || exit 1
printf 'GET /healthcheck HTTP/1.0\r\n\r\n' >&3 || exit 1
response="$(cat <&3)" || exit 1
exec 3<&- 3>&-

# Exact status-line check: HTTP 200, not merely the text "200" anywhere
# in the response (the JSON body can legitimately contain digits).
printf '%s' "$response" | grep -qE '^HTTP/1\.[01] 200' || exit 1
# Parsed-status check: compact JSON emitted by the node, "status":true.
printf '%s' "$response" | grep -qF '"status":true' || exit 1

exit 0
