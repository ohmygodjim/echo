#!/bin/bash
# The kill switch, for real: the engine's unit as shipped, in a namespace, with
# packets captured on a second interface while the tunnel is absent, dropped,
# made anew, and with settings deliberately bound to everything. Run bin/build
# first. Uses sudo; see netns.sh.
set -uo pipefail
. "$(dirname "$0")/netns.sh"

W="$T/ks"
HOME_DIR="$W/home"
SOCK="/run/$UNIT/rpc.sock"
PEER="$REPO/tests/system/peer.py"
failures=0
check() { # check "what" command...
  local what="$1"; shift
  if "$@"; then echo "  ok   $what"; else echo "  FAIL $what"; failures=$((failures + 1)); fi
}

captures=()
cleanup() {
  stop_captures
  sudo systemctl stop "$UNIT-watch" 2>/dev/null
  stop_unit
  sudo ip netns del "$NS" 2>/dev/null
  rm -rf "${W:?}" "${T:?}/destdir"
}
trap cleanup EXIT

start_captures() { # name
  local iface
  for iface in leak0 surfshark0; do
    ns ip link show "$iface" >/dev/null 2>&1 || continue
    sudo ip netns exec "$NS" tcpdump -Z "$(id -un)" -n -U -i "$iface" -w "$W/$1-$iface.pcap" 2>/dev/null &
    captures+=($!)
  done
  sleep 1
}
stop_captures() {
  local pid
  for pid in "${captures[@]}"; do
    sudo pkill -INT -P "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
  done
  captures=()
}
# What an IP stack says for itself (neighbour and multicast chatter) left out.
packets() { # name iface [filter]
  tcpdump -n -r "$W/$1-$2.pcap" "(ip or ip6) and not icmp6 and not igmp ${3:+and ($3)}" 2>/dev/null | wc -l
}
none() { [[ $(packets "$@") -eq 0 ]]; }
some() { [[ $(packets "$@") -gt 0 ]]; }

rpc() { as_user python3 -I "$PEER" rpc "$SOCK" "$@"; }
status() {
  as_user HOME="$HOME_DIR" ECHO_APP_CONFIG_DIR="$HOME_DIR/.config/echo-torrent" "$REPO/build/echo-torrent" status --json 2>/dev/null
}
field() { python3 -I -c 'import json,sys; v=json.load(sys.stdin)
for k in sys.argv[1].split("."): v=v[k]
print(json.dumps(v))' "$1"; }
wait_rpc() { for _ in $(seq 1 60); do rpc session_get >/dev/null 2>&1 && return 0; sleep 0.5; done; return 1; }

TRACKERS="&tr=http%3A%2F%2F198.51.100.7%2Fannounce&tr=udp%3A%2F%2F203.0.113.9%3A6969"
TRACKERS+="&tr=http%3A%2F%2Ftracker.echo-test.invalid%2Fannounce&tr=udp%3A%2F%2F%5B2001%3Adb8%3Affff%3A%3A5%5D%3A6969"
TRACKERS+="&x.pe=198.51.100.9:51413&x.pe=%5B2001%3Adb8%3Affff%3A%3A9%5D:51413"
# Peers, trackers by address and by name, over both protocols; DHT adds its own.
traffic() {
  local hash
  hash=$(od -An -tx1 -N20 /dev/urandom | tr -d ' \n')
  rpc torrent_add "{\"filename\":\"magnet:?xt=urn:btih:$hash$TRACKERS\"}" | grep -q torrent_added ||
    { echo "  FAIL the torrent wasn't added"; failures=$((failures + 1)); }
  sleep "${1:-12}"
  rpc torrent_reannounce >/dev/null
  sleep 3
}

rm -rf "$W"; mkdir -p "$W"
make_namespace
bound() { make_settings "$HOME_DIR" "$HOME_DIR/Downloads" 10.14.0.2 2001:db8::1; }
unbound() { make_settings "$HOME_DIR" "$HOME_DIR/Downloads" 0.0.0.0 ::; }

echo "0. Control: no restriction, settings unbound, the leak preferred (the test can see a leak)"
tunnel_up; routes leak; unbound
start_captures control
start_unit "$HOME_DIR" RestrictNetworkInterfaces ExecStartPre
check "engine answers" wait_rpc
traffic
stop_captures
check "packets on the second interface ($(packets control leak0))" some control leak0
check "name lookups on the second interface too ($(packets control leak0 'port 53'))" some control leak0 "port 53"
stop_unit; tunnel_down

echo "1. VPN absent at start"
routes leak; bound
start_captures absent
start_unit "$HOME_DIR"
check "engine starts and answers with the VPN off" wait_rpc
traffic
stop_captures
check "nothing on the second interface ($(packets absent leak0))" none absent leak0
S=$(status)
check "status: engine ready, blocked" test "$(field engine <<<"$S")$(field vpn.blocked <<<"$S")" = '"ready"true'
check "the list still works" test "$(field torrents <<<"$S" | grep -c hash)" = 1
stop_unit

echo "2. VPN up at start, then dropped"
tunnel_up; routes tunnel; bound
start_captures up
start_unit "$HOME_DIR"
check "engine answers" wait_rpc
traffic
stop_captures
check "traffic goes down the tunnel ($(packets up surfshark0))" some up surfshark0
check "name lookups go down it to the VPN's servers ($(packets up surfshark0 'port 53 and host 162.252.172.57'))" \
  some up surfshark0 "port 53"
check "nothing on the second interface ($(packets up leak0))" none up leak0
S=$(status)
check "status: locked, not blocked ($(field vpn.locked <<<"$S") $(field vpn.blocked <<<"$S"))" \
  test "$(field vpn.locked <<<"$S")$(field vpn.blocked <<<"$S")" = 'truefalse'
tunnel_down; routes leak
start_captures dropped
traffic
stop_captures
check "dropped: nothing on the second interface ($(packets dropped leak0))" none dropped leak0
check "dropped: status blocked" test "$(status | field vpn.blocked)" = true

echo "3. Tunnel made anew (another interface number), engine not yet restarted"
tunnel_up 901; routes tunnel
start_captures anew
traffic
stop_captures
check "nothing down the new tunnel ($(packets anew surfshark0))" none anew surfshark0
check "nothing on the second interface ($(packets anew leak0))" none anew leak0
check "status says it must be restarted" test "$(status | field vpn.blocked)" = true
routes leak
start_captures anew-leak
traffic
stop_captures
check "nor with the second interface preferred ($(packets anew-leak leak0))" none anew-leak leak0

echo "4. The NetworkManager script restarts it"
# On a real machine the restart reads the new tunnel's number; here the number
# systemd reads is the host's, so the stand-in is made with that one.
tunnel_down; tunnel_up; routes tunnel
mkdir -p "$W/shim"
printf '#!/bin/sh\necho "$@" >>%q\nsudo systemctl restart %q\n' "$W/asked" "$UNIT" >"$W/shim/systemctl"
# The tunnel's connection now names another resolver. The script as installed,
# but for the file it writes: the one this unit is shown.
printf '#!/bin/sh\necho 9.9.9.9\n' >"$W/shim/nmcli"
chmod +x "$W/shim/systemctl" "$W/shim/nmcli"
sed "s|^conf=/etc/echo-torrent/resolv.conf\$|conf=$T/destdir/etc/echo-torrent/resolv.conf|" \
  "$REPO/share/system/90-echo-torrent-engine" >"$W/dispatcher"
before=$(sudo systemctl show -p MainPID --value "$UNIT")
PATH="$W/shim:$PATH" sh "$W/dispatcher" surfshark0 up
check "it took the connection's resolver" grep -qx "nameserver 9.9.9.9" "$T/destdir/etc/echo-torrent/resolv.conf"
check "it asked to try-restart the engine only" grep -qx -- "--no-block try-restart echo-torrent-engine.service" "$W/asked"
check "the engine is a new process" test "$(sudo systemctl show -p MainPID --value "$UNIT")" != "$before"
start_captures restarted
check "engine answers" wait_rpc
traffic
stop_captures
check "traffic goes down the tunnel again ($(packets restarted surfshark0))" some restarted surfshark0
check "nothing on the second interface ($(packets restarted leak0))" none restarted leak0
check "names are asked of the new resolver, down the tunnel" some restarted surfshark0 "port 53 and host 9.9.9.9"
stop_unit

echo "5. Settings deliberately bound to everything: the kill switch alone"
routes leak; unbound
SETTINGS="$HOME_DIR/.config/echo-torrent/engine/settings.json"
start_unit "$HOME_DIR"
check "the unit's pre-start check sets such settings right, and it starts" wait_rpc
check "nothing is bound to everything now" sh -c '! grep -q "0\.0\.0\.0" "$1"' sh "$SETTINGS"
check "the unsafe file was kept" compgen -G "$SETTINGS.before-repair-*"
stop_unit
unbound   # unsafe again, and this time unchecked
start_captures unbound-up
start_unit "$HOME_DIR" 'ExecStartPre=*engine-check'
check "engine answers (check skipped)" wait_rpc
traffic
stop_captures
check "VPN up, leak preferred: nothing on the second interface ($(packets unbound-up leak0))" none unbound-up leak0
tunnel_down; routes leak
start_captures unbound-dropped
traffic
stop_captures
check "VPN dropped: nothing ($(packets unbound-dropped leak0))" none unbound-dropped leak0
stop_unit
start_captures unbound-absent
start_unit "$HOME_DIR" 'ExecStartPre=*engine-check'
check "engine answers" wait_rpc
traffic
stop_captures
check "VPN absent at start: nothing ($(packets unbound-absent leak0))" none unbound-absent leak0
stop_unit

echo "6. A resolver on the loopback stub, should the system's resolv.conf show through"
tunnel_up; routes tunnel; bound
start_unit "$HOME_DIR"
check "engine answers" wait_rpc
# From inside the unit's own restrictions: its cgroup is where they are held.
stub() { # address
  sudo systemd-run --quiet --wait --pipe --collect -p "NetworkNamespacePath=/run/netns/$NS" \
    -p "$(unit_properties "$HOME_DIR" | grep '^IPAddressDeny=')" \
    python3 -I -c 'import socket,sys
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
try: s.sendto(b"x",(sys.argv[1],53))
except PermissionError: sys.exit(3)' "$1"
}
stub 127.0.0.53; check "the stub resolver is refused" test $? = 3
stub 127.0.0.1; check "so is the rest of loopback" test $? = 3
stub 10.14.0.2; check "and the tunnel's own address, which is this machine" test $? = 3
stub 10.14.0.3; check "but not another address down the tunnel" test $? = 0
# The tunnel not there when the unit starts: the list of interfaces is then
# empty of real ones, and everything must be refused rather than let through.
away() { # interface address
  sudo systemd-run --quiet --wait --pipe --collect -p "NetworkNamespacePath=/run/netns/$NS" \
    -p "RestrictNetworkInterfaces=$1" python3 -I -c 'import socket,sys
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
try: s.sendto(b"x",(sys.argv[1],9))
except PermissionError: sys.exit(3)' "$2"
}
away echoabsent0 198.51.100.1; check "an absent tunnel lets nothing out" test $? = 3
away echoabsent0 127.0.0.1; check "nor to loopback" test $? = 3
check "and the engine's unit carries the rule" grep -q "127.0.0.0/8" <(sudo systemctl show -p IPAddressDeny --value "$UNIT")
stop_unit; tunnel_down

echo "7. Stop time"
start_unit "$HOME_DIR" 'ExecStartPre=*engine-check'; wait_rpc; traffic 3
began=$(date +%s.%N); stop_unit; awk -v a="$began" -v b="$(date +%s.%N)" 'BEGIN{printf "  stopped in %.1f s\n", b - a}'

# Another interface under the tunnel's name. systemd reads names in the host's
# namespace, so its looking the name up again at a daemon-reload is stood for by
# giving the engine a tunnel its filter doesn't hold (901), and then the new
# interface the number it does.
echo "8. Another interface takes the name, and systemd reads the name again"
tunnel_up 901; routes tunnel; bound
start_unit "$HOME_DIR"
check "engine answers" wait_rpc
tunnel_down; tunnel_up; routes tunnel
sudo systemctl daemon-reload
start_captures adopted
traffic
stop_captures
check "nothing out of the new interface ($(packets adopted surfshark0))" none adopted surfshark0
check "nothing on the second interface ($(packets adopted leak0))" none adopted leak0
stop_unit; tunnel_down

# A peer that takes the connection and then answers no more, so that what the
# engine sent it is still queued when the engine goes.
FAR=198.51.100.9
queued() { ns ss -Htn dst "$FAR" | awk '{n += $3} END {print n + 0}'; }
leftovers() { # how name
  tunnel_with_peer; routes tunnel; bound
  sudo ip -n "$SEED_NS" addr add "$FAR/32" dev seed0
  sudo ip -n "$SEED_NS" route add default dev seed0
  sudo ip netns exec "$SEED_NS" nft -f - <<'NFT'
table inet silent { chain out { type filter hook output priority 0; tcp flags & (syn | ack) == ack drop; }; }
NFT
  sudo ip netns exec "$SEED_NS" python3 -I -c 'import socket,time
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1); s.bind(("0.0.0.0",51413)); s.listen(64)
kept=[]
while True: kept.append(s.accept())' &
  local listener=$!
  start_unit "$HOME_DIR"
  check "engine answers" wait_rpc
  local hash
  hash=$(od -An -tx1 -N20 /dev/urandom | tr -d ' \n')
  rpc torrent_add "{\"filename\":\"magnet:?xt=urn:btih:$hash&x.pe=$FAR:51413\"}" >/dev/null
  for _ in $(seq 1 40); do (($(queued) > 0)) && break; sleep 0.5; done
  check "data is queued for the peer ($(queued) bytes)" test "$(queued)" -gt 0
  case $1 in
    stopped) sudo systemctl stop "$UNIT" ;;
    killed) sudo systemctl kill -s KILL "$UNIT"; sleep 3 ;;
  esac
  # The routes go and the address stays.
  routes leak
  start_captures "$2"
  sleep 15
  stop_captures
  check "$1, then routed elsewhere: nothing on the second interface ($(packets "$2" leak0))" none "$2" leak0
  stop_unit
  sudo pkill -P "$listener" 2>/dev/null; sudo kill "$listener" 2>/dev/null
  sudo ip netns pids "$SEED_NS" | xargs -r sudo kill 2>/dev/null
  ns ss -K dst "$FAR" >/dev/null 2>&1
  tunnel_down; sudo ip netns del "$SEED_NS"
}
echo "9. Data still queued when the engine stops or is killed"
leftovers stopped left-stop
leftovers killed left-kill

echo "10. A firewall flush takes the table away"
tunnel_up; routes tunnel; bound
start_unit "$HOME_DIR"
check "engine answers" wait_rpc
loaded() { ns nft list table inet echo_torrent >/dev/null 2>&1; }
check "the table is loaded" loaded
sudo systemd-run --quiet --collect --unit="$UNIT-watch" -p "NetworkNamespacePath=/run/netns/$NS" \
  "$T/destdir/usr/lib/echo-torrent/engine-lock" watch "$UNIT.service"
sleep 2
ns nft flush ruleset
sleep 2
check "it is loaded again" loaded
start_captures flushed
traffic
stop_captures
check "traffic still goes down the tunnel ($(packets flushed surfshark0))" some flushed surfshark0
sudo systemctl stop "$UNIT-watch"; stop_unit

echo "11. No lock, no engine"
# A second ExecStartPre's failure is what a failing load is to systemd.
properties="$(unit_properties "$HOME_DIR")"
chmod -x "$T/destdir/usr/lib/echo-torrent/engine-lock"
start_kept "$HOME_DIR" "$properties" 2>/dev/null
sleep 2
check "the engine doesn't start" test "$(systemctl show -p ActiveState --value "$UNIT")" != active
stop_unit; tunnel_down

echo "failures: $failures"
exit $((failures > 0))
