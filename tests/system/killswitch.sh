#!/bin/bash
# The kill switch, for real: Echo installed and set up as it ships (its units and
# echo-lock unchanged) for a throwaway user on a WireGuard tunnel, with packets
# captured where they leave this machine's network card and where they come out
# of the tunnel, while the tunnel is absent, dropped, made anew, taken over, and
# with settings deliberately bound to everything. It takes over the machine: a
# throwaway VM only (realrig.sh). Run bin/build first, then
#   sudo env ECHO_TEST_VM=1 tests/system/killswitch.sh
set -uo pipefail
. "$(dirname "$0")/realrig.sh"

captures=()
listener="" tracker=""
cleanup() {
  stop_captures
  [[ -z $listener ]] || kill "$listener" 2>/dev/null
  [[ -z $tracker ]] || kill "$tracker" 2>/dev/null
}

# wire: what left this machine by its card, the VPN's own flow left out.
# tunnel: what came out of the tunnel at the server. imp: what reached the
# impostor of section 8. Neighbour and multicast chatter is left out of all
# (multicast reports carry their ICMPv6 behind a hop-by-hop header).
start_captures() { # name [interface in the world...]
  local name="$1" iface; shift
  (($#)) || set -- wup0 wgsrv
  for iface in "$@"; do
    W tcpdump -Z root -Q in -n -U -i "$iface" -w "$RIG/$name-$iface.pcap" 2>/dev/null &
    captures+=($!)
  done
  sleep 1
}
stop_captures() {
  local pid
  sleep 1
  for pid in "${captures[@]}"; do
    pkill -INT -P "$pid" 2>/dev/null
    kill -INT "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
  done
  captures=()
}
listed() { # name wire|tunnel|imp [filter]
  local file iface own="(ip or ip6) and not icmp6 and not (ip6[6] = 0 and ip6[40] = 58) and not igmp"
  case $2 in
    # The VPN's own flow, both halves: what goes to its server, and this
    # machine's "port unreachable" to what the server still sends to the port
    # of a tunnel just taken down (the quoted datagram's source port is 51820).
    wire) iface=wup0; own+=" and not (udp and dst host 198.51.100.1 and dst port 51820)"
      own+=" and not (icmp[0] = 3 and icmp[1] = 3 and icmp[28:2] = 51820)" ;;
    tunnel) iface=wgsrv ;;
    imp) iface=imp0 ;;
  esac
  file="$RIG/$1-$iface.pcap"
  [[ -s $file ]] || { echo "no capture $file" >&2; return 1; }
  tcpdump -n ${VERBOSE:-} -r "$file" "$own ${3:+and ($3)}" 2>/dev/null
}
packets() { listed "$@" | wc -l; }
# A capture that isn't there is never "nothing".
none() {
  local seen
  seen="$(listed "$@")" || return 1
  [[ -z $seen ]] || { VERBOSE=-v listed "$@" | head -12 | sed 's/^/       /'; return 1; }
}
some() { [[ $(packets "$@") -gt 0 ]]; }

rpc() { as_user python3 -I "$PEER" rpc "$SOCK" "$@"; }
status() { as_user "$APP" status --json 2>/dev/null; }
field() { python3 -I -c 'import json,sys; v=json.load(sys.stdin)
for k in sys.argv[1].split("."): v=v[k]
print(json.dumps(v))' "$1"; }
wait_rpc() { for _ in $(seq 1 60); do rpc session_get >/dev/null 2>&1 && return 0; sleep 0.5; done; return 1; }
record() { jq -r "$1" "/run/echo-torrent/$TUSER/tunnel.json"; }
# The watcher has had its say on what just changed.
settle() { sleep 4; }

TRACKERS="&tr=http%3A%2F%2F198.51.100.7%2Fannounce&tr=udp%3A%2F%2F203.0.113.9%3A6969"
TRACKERS+="&tr=http%3A%2F%2Ftracker.echo-test.invalid%2Fannounce&tr=udp%3A%2F%2F%5B2001%3Adb8%3Affff%3A%3A5%5D%3A6969"
TRACKERS+="&x.pe=198.51.100.9:51413&x.pe=%5B2001%3Adb8%3Affff%3A%3A9%5D:51413"
# Peers, trackers by address and by name, over both protocols; DHT adds its own.
# A name not asked before each time, so that a lookup really is made.
traffic() {
  local hash
  hash=$(od -An -tx1 -N20 /dev/urandom | tr -d ' \n')
  rpc torrent_add "{\"filename\":\"magnet:?xt=urn:btih:$hash$TRACKERS&tr=http%3A%2F%2Ft${hash:0:8}.echo-test.invalid%2Fannounce\"}" |
    grep -q torrent_added || { echo "  FAIL the torrent wasn't added"; failures=$((failures + 1)); }
  sleep "${1:-12}"
  rpc torrent_reannounce >/dev/null 2>&1
  sleep 3
}
DOWNLOADS="$THOME/Downloads"
SETTINGS="$CONFIG/engine/settings.json"
bound() { write_settings 10.14.0.2 2001:db8::1 "$DOWNLOADS"; }
unbound() { write_settings 0.0.0.0 :: "$DOWNLOADS"; }
# The shipped unit but for its check of the settings.
skip_settings_check() {
  test_dropin 'ExecStartPre=' 'ExecStartPre=/usr/bin/echo-torrent self-test' \
    'ExecStartPre=+/usr/bin/systemctl restart echo-torrent-verify@%i.service' \
    'ExecStartPre=+/usr/lib/echo-torrent/echo-lock confirm %i'
}
restart_unit() { stop_unit; settle; start_unit; }

rig_up
uid=$(id -u "$TUSER")
TABLE="echo_torrent_$uid"
as_user mkdir -p "$DOWNLOADS"
bound
as_user sh -c 'printf "{\"downloadDir\":\"%s\"}\n" "$1" >"$0"' "$CONFIG/echo-torrent.json" "$DOWNLOADS"
check "echo-lock sets the user up on the VPN" lock_setup "$DOWNLOADS"
check "the watcher runs" systemctl is-active --quiet "$WATCH"

echo "0. Control: no unit and no lock, settings unbound, the leak preferred (the test can see a leak)"
prefer leak; unbound
start_captures control
# The same engine, user and settings, with nothing but the VPN's name servers:
# as in the unit's empty /run, systemd-resolved can't be asked instead.
systemd-run --quiet --collect --unit=echo-rig-bare -p "User=$TUSER" -p RuntimeDirectory=echo-torrent-engine/$TUSER \
  -p TemporaryFileSystem=/run/systemd/resolve -p "BindReadOnlyPaths=/etc/echo-torrent/$TUSER/resolv.conf:$(readlink -f /etc/resolv.conf)" \
  -- /usr/lib/echo-torrent/echo-torrent-engine -f -g "$CONFIG/engine" --log-level=warn
check "engine answers" wait_rpc
traffic
stop_captures
check "packets on the card ($(packets control wire))" some control wire
check "name lookups on the card too ($(packets control wire 'port 53'))" some control wire "port 53"
systemctl stop echo-rig-bare
prefer tunnel
rm -rf "${CONFIG:?}/engine"; bound

echo "1. VPN absent at start"
tunnel_down; settle
start_captures absent
start_unit
check "engine starts and answers with the VPN off" wait_rpc
traffic
stop_captures
check "nothing on the card ($(packets absent wire))" none absent wire
S=$(status)
check "status: engine ready, blocked ($(field engine <<<"$S") $(field vpn.blocked <<<"$S"))" \
  test "$(field engine <<<"$S")$(field vpn.blocked <<<"$S")" = '"ready"true'
check "the list still works" test "$(field torrents <<<"$S" | grep -c hash)" = 1
stop_unit

echo "2. VPN up at start, then dropped"
tunnel_up; settle
start_captures up
start_unit
check "engine answers" wait_rpc
traffic
stop_captures
check "traffic goes down the tunnel ($(packets up tunnel))" some up tunnel
check "name lookups go down it to the VPN's servers ($(packets up tunnel 'port 53 and host 162.252.172.57'))" \
  some up tunnel "port 53 and (host 162.252.172.57 or host 149.154.159.92)"
check "nothing on the card ($(packets up wire))" none up wire
S=$(status)
check "status: locked, not blocked ($(field vpn.locked <<<"$S") $(field vpn.blocked <<<"$S"))" \
  test "$(field vpn.locked <<<"$S")$(field vpn.blocked <<<"$S")" = 'truefalse'
old_index=$(ip -j link show surfshark0 | jq '.[0].ifindex')
tunnel_down; settle
start_captures dropped
traffic
stop_captures
check "dropped: nothing on the card ($(packets dropped wire))" none dropped wire
check "dropped: status blocked" test "$(status | field vpn.blocked)" = true

echo "3. Tunnel made anew (another interface number), engine not yet restarted"
freeze_watcher
before=$(engine_pid)
tunnel_up
check "it has another number" test "$(ip -j link show surfshark0 | jq '.[0].ifindex')" != "$old_index"
start_captures anew
traffic
stop_captures
check "the engine is the same process" test "$(engine_pid)" = "$before"
check "nothing down the new tunnel ($(packets anew tunnel))" none anew tunnel
check "nothing on the card ($(packets anew wire))" none anew wire
check "status says it must be restarted" test "$(status | field vpn.blocked)" = true
prefer leak
start_captures anew-leak
traffic
stop_captures
check "nor with the card preferred ($(packets anew-leak wire))" none anew-leak wire
prefer tunnel

echo "4. The watcher restarts it, with the connection's new name server"
resolvectl dns surfshark0 9.9.9.9
thaw_watcher
moved() { [[ $(engine_pid) != "$before" && $(engine_pid) != 0 ]] && active; }
check "the engine is a new process" until_true 60 moved
check "it took the connection's resolver" grep -qx "nameserver 9.9.9.9" "/etc/echo-torrent/$TUSER/resolv.conf"
check "engine answers" wait_rpc
start_captures restarted
traffic
stop_captures
check "traffic goes down the tunnel again ($(packets restarted tunnel))" some restarted tunnel
check "nothing on the card ($(packets restarted wire))" none restarted wire
check "names are asked of the new resolver, down the tunnel" some restarted tunnel "port 53 and host 9.9.9.9"
resolvectl revert surfshark0
check "the installed echo-lock is the tree's, and executable" sh -c 'cmp -s "$0" /usr/lib/echo-torrent/echo-lock && test -x /usr/lib/echo-torrent/echo-lock' "$REPO/share/system/echo-lock"
stop_unit

echo "5. Settings deliberately bound to everything: the kill switch alone"
tunnel_down; tunnel_up; settle
# The watcher may have started the engine again for the changes above, and the
# daemon writes its own settings as it goes: stopped before they are written.
stop_unit
check "the engine is stopped before the settings are changed" sh -c '! systemctl is-active --quiet "$0"' "$UNIT"
unbound
rm -f "$SETTINGS".before-repair-*
start_unit
check "the unit's pre-start check sets such settings right, and it starts" wait_rpc
check "nothing is bound to everything now" sh -c '! grep -q "0\.0\.0\.0" "$1"' sh "$SETTINGS"
check "the unsafe file was kept" compgen -G "$SETTINGS.before-repair-*"
stop_unit
skip_settings_check
unbound # unsafe again, and this time unchecked
start_unit
check "engine answers (check skipped)" wait_rpc
check "and really is bound to everything" grep -q '"bind-address-ipv4": *"0\.0\.0\.0"' "$SETTINGS"
# The unit's and table's own layers first, the watcher held back.
freeze_watcher
prefer leak
start_captures unbound-up
traffic
stop_captures
check "VPN up, leak preferred, watcher held: nothing on the card ($(packets unbound-up wire))" none unbound-up wire
thaw_watcher; settle
start_captures unbound-watched
traffic
stop_captures
check "VPN up, leak preferred: nothing on the card ($(packets unbound-watched wire))" none unbound-watched wire
prefer tunnel; tunnel_down; settle
start_captures unbound-dropped
traffic
stop_captures
check "VPN dropped: nothing ($(packets unbound-dropped wire))" none unbound-dropped wire
stop_unit; settle
start_captures unbound-absent
start_unit
check "engine answers" wait_rpc
traffic
stop_captures
check "VPN absent at start: nothing ($(packets unbound-absent wire))" none unbound-absent wire
stop_unit
test_dropin
bound

echo "6. A resolver on the loopback stub, should the system's resolv.conf show through"
tunnel_up; settle
start_unit
check "engine answers" wait_rpc
send='import socket,sys
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
try: s.sendto(b"x",(sys.argv[1],int(sys.argv[2])))
except PermissionError: sys.exit(3)'
# From inside the engine's own cgroup, where its restrictions are held.
inside() { # address port
  sh -c 'echo $$ >"$0/cgroup.procs" || exit 9; exec python3 -I -c "$1" "$2" "$3"' \
    "/sys/fs/cgroup$(systemctl show -p ControlGroup --value "$UNIT")" "$send" "$1" "$2"
}
inside 127.0.0.53 53; check "the stub resolver is refused" test $? = 3
inside 127.0.0.1 53; check "so is the rest of loopback" test $? = 3
inside 10.14.0.2 53; check "and the tunnel's own address, which is this machine" test $? = 3
inside 10.14.0.3 53; check "and any private address down the tunnel" test $? = 3
inside 162.252.172.57 53; check "but not the VPN's resolver" test $? = 0
inside 198.51.100.7 53; check "nor a public address down the tunnel" test $? = 0
# The tunnel not there: everything must be refused rather than let through.
tunnel_down; settle
python3 -I -c "$send" 198.51.100.7 9; check "outside the unit, the card would carry it" test $? = 0
inside 198.51.100.7 9; check "an absent tunnel lets nothing out" test $? = 3
inside 127.0.0.1 9; check "nor to loopback" test $? = 3
# The unit's rule alone, naming an interface that isn't there.
away() { # interface address
  systemd-run --quiet --wait --pipe --collect -p "RestrictNetworkInterfaces=$1" python3 -I -c "$send" "$2" 9
}
away echoabsent0 198.51.100.7; check "a unit naming only an absent interface lets nothing out" test $? = 3
away echoabsent0 127.0.0.1; check "nor to loopback" test $? = 3
check "and the engine's unit carries the rule" grep -q "127.0.0.0/8" <(systemctl show -p IPAddressDeny --value "$UNIT")
stop_unit

echo "7. Stop time"
tunnel_up; settle
start_unit; check "engine answers" wait_rpc; traffic 3
began=$(date +%s.%N); stop_unit; awk -v a="$began" -v b="$(date +%s.%N)" 'BEGIN{printf "  stopped in %.1f s\n", b - a}'

# Another interface under the tunnel's name, and systemd reading names again at
# a daemon-reload. The watcher is held back first, so the table stands alone.
echo "8. Another interface takes the name, and systemd reads the name again"
start_unit
check "engine answers" wait_rpc
freeze_watcher
tunnel_down
ip link add surfshark0 type veth peer name imp0 netns "$WORLD"
W ip addr add 10.14.0.1/16 dev imp0
W ip link set imp0 up
ip addr add 10.14.0.2/16 dev surfshark0
ip link set surfshark0 up
ip route add default via 10.14.0.1 dev surfshark0 metric 50
systemctl daemon-reload
start_captures adopted wup0 imp0
traffic
stop_captures
check "nothing out of the new interface ($(packets adopted imp))" none adopted imp
check "nothing on the card ($(packets adopted wire))" none adopted wire
start_captures seen imp0
python3 -I -c "$send" 198.51.100.7 9
stop_captures
check "outside the unit, the new interface carries packets" some seen imp
thaw_watcher
check "the watcher stops the engine" until_true 40 sh -c '! systemctl is-active --quiet "$0"' "$UNIT"
failed_state() { [[ $(record .state) == failed ]]; }
check "and records that the VPN isn't the approved one" until_true 20 failed_state
tunnel_down

# A peer that takes the connection and then answers no more, so that what the
# engine sent it is still queued when the engine goes.
tunnel_up; settle
stop_unit
FAR=$PEER_ADDR
queued() { ss -Htn dst "$FAR" | awk '{n += $3} END {print n + 0}'; }
leftovers() { # how name
  W nft -f - <<'NFT'
table inet silent { chain out { type filter hook output priority 0; tcp sport 51413 tcp flags & (syn | ack) == ack drop; }; }
NFT
  W python3 -I -c 'import socket
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1); s.bind(("0.0.0.0",51413)); s.listen(64)
kept=[]
while True: kept.append(s.accept())' &
  listener=$!
  # The engine reads no peer from a magnet link (x.pe), so a tracker names it.
  W python3 -I -c 'import http.server,socket,struct,sys
body=b"d8:intervali30e5:peers6:"+socket.inet_aton(sys.argv[1])+struct.pack(">H",51413)+b"e"
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200); self.send_header("Content-Length",str(len(body))); self.end_headers(); self.wfile.write(body)
    def log_message(self,*a): pass
http.server.ThreadingHTTPServer(("198.51.100.7",8080),H).serve_forever()' "$FAR" &
  tracker=$!
  # A list of its own, over TCP, so that what waits is in the kernel's queue.
  rm -rf "${CONFIG:?}/engine"; EXTRA_SETTINGS='"utp-enabled":false' bound
  start_unit
  check "engine answers" wait_rpc
  local hash
  hash=$(od -An -tx1 -N20 /dev/urandom | tr -d ' \n')
  rpc torrent_add "{\"filename\":\"magnet:?xt=urn:btih:$hash&tr=http%3A%2F%2F198.51.100.7%3A8080%2Fannounce\"}" >/dev/null
  for _ in $(seq 1 60); do (($(queued) > 0)) && break; sleep 0.5; done
  check "data is queued for the peer ($(queued) bytes)" test "$(queued)" -gt 0
  # What the unit and the table do by themselves, the watcher held back.
  freeze_watcher
  case $1 in
    stopped) systemctl stop "$UNIT" ;;
    killed) systemctl kill -s KILL "$UNIT"; sleep 3 ;;
  esac
  # The routes go and the address stays.
  ip route del default dev surfshark0
  ip -6 route del default dev surfshark0
  start_captures "$2"
  sleep 15
  stop_captures
  check "$1, then routed elsewhere: nothing on the card ($(packets "$2" wire))" none "$2" wire
  thaw_watcher
  stop_unit
  pkill -P "$listener" 2>/dev/null; kill "$listener" 2>/dev/null; wait "$listener" 2>/dev/null
  kill "$tracker" 2>/dev/null; wait "$tracker" 2>/dev/null
  listener="" tracker=""
  W ss -K dst 10.14.0.2 >/dev/null 2>&1
  ss -K dst "$FAR" >/dev/null 2>&1
  W nft delete table inet silent
  tunnel_down; tunnel_up; settle
}
echo "9. Data still queued when the engine stops or is killed"
leftovers stopped left-stop
leftovers killed left-kill

echo "10. A firewall flush takes the table away"
rm -rf "${CONFIG:?}/engine"; bound
start_unit
check "engine answers" wait_rpc
loaded() { nft list table inet "$TABLE" >/dev/null 2>&1; }
check "the table is loaded" loaded
before=$(engine_pid)
nft flush ruleset
back() { loaded && active && [[ $(engine_pid) != "$before" && $(engine_pid) != 0 ]]; }
check "it is loaded again, for a new engine process" until_true 60 back
check "engine answers" wait_rpc
start_captures flushed
traffic
stop_captures
check "traffic still goes down the tunnel ($(packets flushed tunnel))" some flushed tunnel
check "nothing on the card ($(packets flushed wire))" none flushed wire
stop_unit

echo "11. No lock, no engine"
chmod -x /usr/lib/echo-torrent/echo-lock
start_captures nolock
start_unit 2>/dev/null
started=$?
sleep 5
stop_captures
check "the start is refused" test "$started" != 0
check "the engine doesn't start" test "$(systemctl show -p ActiveState --value "$UNIT")" != active
check "and there is no engine process" test "$(engine_pid)" = 0
check "nothing on the card ($(packets nolock wire))" none nolock wire
chmod 755 /usr/lib/echo-torrent/echo-lock
stop_unit
start_unit
check "with the lock back it starts" wait_rpc
stop_unit

echo "failures: $failures"
exit $((failures > 0))
