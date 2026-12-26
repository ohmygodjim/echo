#!/bin/bash
# What the real engine makes of settings.json, against what engine-check says of
# it: whatever passes must leave the engine with its RPC on the Unix socket only
# and local discovery and port forwarding off. In a network namespace, so an
# engine that does open up opens up to nobody. Run bin/build first. Uses sudo.
set -uo pipefail
. "$(dirname "$0")/netns.sh"

APP="$REPO/build/echo-torrent"
ENGINE="$REPO/build/engine/echo-torrent-engine"
PEER="$REPO/tests/system/peer.py"
CONFIG="$T/config"
SOCK="$CONFIG/rpc.sock"
SETTINGS="$CONFIG/engine/settings.json"
failures=0
check() { local what="$1"; shift
  if "$@"; then echo "  ok   $what"; else echo "  FAIL $what"; failures=$((failures + 1)); fi; }

tear_down() {
  stop
  sudo ip netns del "$NS" 2>/dev/null
  rm -rf "$T"
}
trap tear_down EXIT

engine_pid=
start() {
  rm -f "$SOCK"
  as_user HOME="$T" TRANSMISSION_WEB_HOME=/nonexistent sh -c 'echo $$ >"$0"; exec "$@"' "$T/engine.pid" \
    "$ENGINE" -f -g "$CONFIG/engine" --log-level=error >>"$T/engine.log" 2>&1 &
  engine_pid=$!
  sleep 2
}
stop() {
  [[ -n $engine_pid ]] || return 0
  kill "$(cat "$T/engine.pid")" 2>/dev/null
  wait "$engine_pid" 2>/dev/null
  engine_pid=
}
# What the running engine really does: "rpc=… lpd=… portmap=…".
behaviour() {
  local tcp lpd session
  tcp=$(ns ss -Hltn | awk '$4 !~ /:51415$/ {print $4}' | sort -u | tr '\n' ' ')
  lpd=$(ns ss -Huan | grep -c ':6771 ')
  if [[ -S $SOCK ]]; then
    session=$(as_user python3 -I "$PEER" rpc "$SOCK" session_get '{"fields":["lpd_enabled","port_forwarding_enabled"]}' |
      python3 -I -c 'import json,sys; r=json.load(sys.stdin)["result"]; print("lpd=%d portmap=%d" % (r["lpd_enabled"], r["port_forwarding_enabled"]))')
  fi
  echo "rpc-tcp=[${tcp% }] discovery-sockets=$lpd unix=$([[ -S $SOCK ]] && echo yes || echo no) ${session:-}"
}
safe() { [[ $1 == "rpc-tcp=[] discovery-sockets=0 unix=yes lpd=0 portmap=0" ]]; }
# engine-check as typed, and as the unit runs it (with its runtime directory).
by_hand() { as_user HOME="$T" ECHO_APP_CONFIG_DIR="$CONFIG" QT_QPA_PLATFORM=offscreen "$APP" engine-check 2>>"$T/check.log"; }
by_unit() { as_user HOME="$T" ECHO_APP_CONFIG_DIR="$CONFIG" QT_QPA_PLATFORM=offscreen RUNTIME_DIRECTORY="$CONFIG" \
  "$APP" engine-check 2>>"$T/check.log"; }

rm -rf "$T"; mkdir -p "$CONFIG/engine" "$T/dl"
make_namespace; tunnel_up 900001
routes tunnel
printf '{"downloadDir":"%s","mount":""}\n' "$T/dl" >"$CONFIG/echo-torrent.json"

base="\"rpc-enabled\":true,\"rpc-socket-mode\":\"0600\",\"rpc-authentication-required\":false,\
\"bind-address-ipv4\":\"10.14.0.2\",\"bind-address-ipv6\":\"2001:db8::1\",\"peer-port\":51415,\"download-dir\":\"$T/dl\""
rpc="\"rpc-bind-address\":\"unix:$SOCK\""
off='"lpd-enabled":false,"port-forwarding-enabled":false'

# one NAME passes|refused JSON
one() {
  local name="$1" expect="$2" did said=refused
  printf '%s' "$3" >"$SETTINGS"
  by_hand && said=passes
  cp "$SETTINGS" "$T/given.json"
  start; did=$(behaviour); stop
  cp "$T/given.json" "$SETTINGS"
  echo "- $name: engine-check $said; engine would be $did"
  check "engine-check $expect" test "$said" = "$expect"
  if [[ $said == passes ]]; then
    check "and the engine is safe" safe "$did"
  else
    check "the unit's check sets it right" by_unit
    start; did=$(behaviour); stop
    check "and then the engine is safe ($did)" safe "$did"
  fi
}

one "safe" passes "{$base,$rpc,$off}"
check "what the engine writes back still passes" by_hand
one "safe, underscores" passes "{$base,\"rpc_bind_address\":\"unix:$SOCK\",\"lpd_enabled\":false,\"port_forwarding_enabled\":false}"
one "local discovery both ways" refused "{$base,$rpc,$off,\"lpd_enabled\":true}"
one "port forwarding both ways" refused "{$base,$rpc,$off,\"port_forwarding_enabled\":true}"
one "no RPC address" refused "{$base,$off}"
one "a socket path too long" refused "{$base,$off,\"rpc-bind-address\":\"unix:/$(printf 'a%.0s' {1..110})\"}"
one "a second, TCP, RPC address" refused "{$base,$off,$rpc,\"rpc_bind_address\":\"0.0.0.0\"}"
one "no discovery keys" refused "{$base,$rpc}"
one "half a surrogate (unreadable to the engine)" refused "{$base,$rpc,$off,\"x\":\"\\ud800\"}"
one "nested too deep for the engine" refused "{$base,$rpc,$off,\"x\":$(printf '[%.0s' {1..80})$(printf ']%.0s' {1..80})}"

echo "failures: $failures"
exit $((failures > 0))
