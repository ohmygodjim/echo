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
  sudo ip netns del "$NS-peer" 2>/dev/null
  sudo rm -rf "/run/echo-torrent-lock/$UNIT.service"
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
stub 10.0.0.1; check "and a private network's, down the tunnel or not" test $? = 3
stub 198.51.100.7; check "but not a public address down the tunnel" test $? = 0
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

# Marked packets, as a firewall or a split tunnel may mark them, are held to the
# same tunnel: only WireGuard's own, encrypted, are let by.
echo "8b. The same, with the engine's packets marked and their priority written over"
tunnel_up 901; routes tunnel; bound
start_unit "$HOME_DIR"
check "engine answers" wait_rpc
ns nft -f - <<'NFT'
table inet marker {
  chain out { type filter hook output priority -300; meta mark set 0x55; }
  # And another's rules that write over the priority, before and after the lock's.
  chain late { type filter hook output priority 400; meta priority set none; }
  chain last { type filter hook postrouting priority mangle; meta priority set none; }
}
NFT
tunnel_down; tunnel_up; routes tunnel
sudo systemctl daemon-reload
start_captures marked
traffic
stop_captures
check "nothing out of the new interface ($(packets marked surfshark0))" none marked surfshark0
ns nft delete table inet marker
stop_unit; tunnel_down

# A peer that takes the connection and then answers no more, so that what was
# sent to it is still queued when the unit goes. The engine dials when it likes,
# so a stand-in runs in the unit in its place: the same restrictions, the same
# lock, and data it can be seen to have queued.
FAR=198.51.100.9
# It is the first process of the unit's own PID namespace, which has to ask to be
# ended by SIGTERM.
SENDER='import signal, socket, sys, time
signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))
s = socket.socket(); s.bind(("10.14.0.2", 0)); s.connect(("198.51.100.9", 51413)); s.sendall(bytes(60000)); time.sleep(600)'
queued() { ns ss -Htn dst "$FAR" | awk '{n += $3} END {print n + 0}'; }
# Any other program, using the tunnel's address by another interface.
another() { ns python3 -I -c 'import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("10.14.0.2", 0))
for _ in range(3): s.sendto(b"another program", ("198.51.100.77", 4000))'; }
leftovers() { # how name
  tunnel_with_peer; routes tunnel; bound
  sudo ip -n "$SEED_NS" addr add "$FAR/32" dev seed0
  sudo ip -n "$SEED_NS" route add default dev seed0
  sudo ip netns exec "$SEED_NS" nft -f - <<'NFT'
table inet silent { chain out { type filter hook output priority 0; tcp flags & (syn | ack) == ack drop; }; }
NFT
  sudo ip netns exec "$SEED_NS" python3 -I -c 'import socket
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1); s.bind(("0.0.0.0",51413)); s.listen(64)
kept=[]
while True: kept.append(s.accept())' &
  local listener=$! properties code
  sleep 1
  code="exec(__import__('base64').b64decode('$(base64 -w0 <<<"$SENDER")'))"
  properties="$(unit_properties "$HOME_DIR")"
  properties="$(sed "s|^ExecStart=.*|ExecStart=/usr/bin/python3 -I -c $code|" <<<"$properties")"
  start_kept "$HOME_DIR" "$properties" 'ExecStartPre=*engine-check'
  for _ in $(seq 1 40); do (($(queued) > 0)) && break; sleep 0.5; done
  local held
  held=$(queued)
  check "data is queued for the peer ($held bytes)" test "$held" -gt 0
  case $1 in
    stopped) sudo systemctl stop "$UNIT" ;;
    killed) sudo systemctl kill -s KILL "$UNIT"; sleep 3 ;;
  esac
  # The routes go and the address stays.
  routes leak
  start_captures "$2"
  sleep 15
  stop_captures
  check "$1, then routed elsewhere: nothing on the second interface ($(packets "$2" leak0))" \
    test "$held" -gt 0 -a "$(packets "$2" leak0)" -eq 0
  start_captures "$2-other"
  another
  sleep 1
  stop_captures
  check "another program may use the address there ($(packets "$2-other" leak0))" some "$2-other" leak0
  stop_unit
  sudo pkill -P "$listener" 2>/dev/null; sudo kill "$listener" 2>/dev/null
  sudo ip netns pids "$SEED_NS" | xargs -r sudo kill 2>/dev/null
  ns ss -K dst "$FAR" >/dev/null 2>&1
  tunnel_down; sudo ip netns del "$SEED_NS"
}
echo "9. Data still queued when the engine stops or is killed"
leftovers stopped left-stop
leftovers killed left-kill

# The engine with the unit that watches its lock, bound to it as installed.
loaded() { ns nft list chain inet echo_torrent judge 2>/dev/null | grep -q drop; }
state() { systemctl show -p ActiveState --value "$1"; }
gone() { # unit: stopped, after the fifteen seconds it may take to say goodbye
  for _ in $(seq 1 120); do case $(state "$1") in inactive | failed) return 0 ;; esac; sleep 0.5; done; return 1
}
start_watched() {
  local properties
  properties="$(unit_properties "$HOME_DIR")"
  # NetworkManager would answer for the host's surfshark0, not the test's, so
  # a stand-in says who connected the test's: another, unless a section says.
  mkdir -p "$W/nm"
  rm -f "$W/nm/stop-engine"
  # The flag file has it stop the engine while the watcher waits for its answer.
  printf '#!/bin/sh\nif [ -e %q ]; then systemctl --no-block stop %q; sleep 1; fi\ncat %q\n' \
    "$W/nm/stop-engine" "$UNIT.service" "$W/nm/state" >"$W/nm/nmcli"
  chmod +x "$W/nm/nmcli"
  echo "100 (connected (externally))" >"$W/nm/state"
  sudo systemd-run --quiet --collect --unit="$UNIT-watch" -p "NetworkNamespacePath=/run/netns/$NS" \
    -E "PATH=$W/nm:/usr/bin" -p Restart=always -p RestartSec=1 -p StartLimitIntervalSec=0 \
    "$T/destdir/usr/lib/echo-torrent/engine-lock" watch "$UNIT.service"
  start_kept "$HOME_DIR" "$properties"$'\n'"BindsTo=$UNIT-watch.service"$'\n'"After=$UNIT-watch.service"
}
stop_watched() { stop_unit; sudo systemctl stop "$UNIT-watch" 2>/dev/null; sudo systemctl reset-failed "$UNIT-watch" 2>/dev/null; }

echo "10. The lock is flushed away, or emptied"
tunnel_up; routes tunnel; bound
start_watched
check "engine answers" wait_rpc
check "the table is loaded" loaded
for how in "flush ruleset" "flush table inet echo_torrent" "delete table inet echo_torrent"; do
  # shellcheck disable=SC2086
  ns nft $how
  sleep 2
  check "$how: it is put back" loaded
done
check "the engine runs on" test "$(state "$UNIT")" = active
start_captures flushed
traffic
stop_captures
check "traffic still goes down the tunnel ($(packets flushed surfshark0))" some flushed surfshark0

# How long until it is back, with the firewall's other users busy.
echo "10a. A flush amid other changes"
while :; do ns nft 'add table inet noise; add chain inet noise c; delete table inet noise' 2>/dev/null; done &
noise=$!
sleep 1
for again in 1 2 3; do
  began=$(date +%s%N)
  ns nft flush ruleset
  until loaded || (($(date +%s%N) - began > 10000000000)); do sleep 0.05; done
  took=$((($(date +%s%N) - began) / 1000000))
  check "flush $again: the lock is back in under 2 s ($took ms)" test "$took" -lt 2000
  sleep 1
done
kill "$noise"; wait "$noise" 2>/dev/null
check "the engine runs on" test "$(state "$UNIT")" = active

echo "10b. A record that can't be read, or says nothing, is no match"
record="/run/echo-torrent-lock/$UNIT.service"
for spoil in pin listed; do
  sudo truncate -s 0 "$record/$spoil"
  ns nft flush table inet echo_torrent
  check "empty $spoil: the engine is stopped" gone "$UNIT"
  check "and nothing may leave" sh -c 'sudo ip netns exec "$1" nft list chain inet echo_torrent judge | grep -q "meta priority ecec:1 drop"' sh "$NS"
  stop_watched
  start_watched
  check "engine answers again" wait_rpc
done

# The VPN going is no change to the lock: the engine runs on, shut in.
echo "10c. The tunnel goes and comes back, connected by NetworkManager"
was=$(systemctl show -p MainPID --value "$UNIT")
tunnel_down; routes leak
sleep 8
check "VPN off: the engine runs on, shut in" test "$(systemctl show -p MainPID --value "$UNIT")" = "$was"
start_captures off
traffic 3
stop_captures
check "and nothing leaves ($(packets off leak0))" none off leak0
echo "100 (connected)" >"$W/nm/state"
tunnel_up; routes tunnel
for _ in $(seq 1 60); do
  now=$(systemctl show -p MainPID --value "$UNIT")
  [[ $now != "$was" && $now != 0 ]] && break
  sleep 0.5
done
check "VPN on: the engine is started afresh, by itself" test "$now" != "$was" -a "$now" != 0
check "engine answers" wait_rpc
start_captures back
traffic
stop_captures
check "traffic goes down the new tunnel ($(packets back surfshark0))" some back surfshark0
check "and no reason to stop is given" test ! -e "/run/echo-torrent-lock/$UNIT.service/stopped"
# A stop or a start in the middle of the watcher's look, as its own restart
# makes, must not read as someone else's doing.
tunnel_down; routes leak
touch "$W/nm/stop-engine"
tunnel_up; routes tunnel
check "the engine is stopped while the watcher looks" gone "$UNIT"
sleep 3
check "which is not taken for another's interface" test ! -e "/run/echo-torrent-lock/$UNIT.service/stopped"
rm -f "$W/nm/stop-engine"
echo "100 (connected (externally))" >"$W/nm/state"

stop_watched
echo "10d. A load that is killed halfway"
refused() { ! "$@" >/dev/null 2>&1; }
mkdir -p "$W/slow"
printf '#!/bin/sh\nsleep 30\n' >"$W/slow/nft"
chmod +x "$W/slow/nft"
sudo systemd-run --quiet --collect --unit="$UNIT-load" -p "NetworkNamespacePath=/run/netns/$NS" \
  -E "PATH=$W/slow:/usr/bin" "$T/destdir/usr/lib/echo-torrent/engine-lock" load
sleep 2
loading="/run/echo-torrent-lock/$UNIT-load.service/turn/mutex"
check "a load holds its turn" refused sudo flock -n "$loading" true
sudo systemctl kill -s KILL "$UNIT-load"
sleep 1
check "and lets go of it when killed" sudo flock -n "$loading" true
sudo systemctl reset-failed "$UNIT-load" 2>/dev/null

echo "10e. Who can hold the turn the watcher waits for"
tunnel_up; routes tunnel; bound
start_watched
check "engine answers" wait_rpc
kept="/run/echo-torrent-lock/$UNIT.service"
mutex="$kept/turn/mutex"
inside=(sudo nsenter -t "$(systemctl show -p MainPID --value "$UNIT")" -m
  setpriv "--reuid=$(id -u)" "--regid=$(id -g)" --clear-groups)
check "the turn's file is there, root's alone" test "$(sudo stat -c '%a %u' "$mutex")" = "600 0"
check "an ordinary user can't open it" refused cat "$mutex"
check "nor the folder it is in" refused flock -n "$kept/turn" true
check "the engine sees the lock's folder" "${inside[@]}" test -d "$kept"
check "but can't open the turn's file" refused "${inside[@]}" cat "$mutex"

echo "10f. Something holds the turn and doesn't let go"
sudo systemd-run --quiet --collect --unit="$UNIT-hold" flock "$mutex" sleep 60
held=$SECONDS
for _ in $(seq 1 30); do [[ -e $kept/stopped ]] && break; sleep 0.5; done
check "the watcher gives up within ten seconds ($((SECONDS - held)) s)" test -e "$kept/stopped"
check "with its own reason" grep -qx lock-stuck "$kept/stopped"
shut() { local tag; tag="$(ns nft list chain inet echo_torrent tag)" && [[ $tag == *drop* && $tag != *oif* ]]; }
check "the lock is shut" shut
check "and the engine stopped" gone "$UNIT"
sudo systemctl stop "$UNIT-hold" 2>/dev/null

echo "11. The watcher dies"
sudo systemctl kill -s KILL "$UNIT-watch"
check "the engine stops with it" gone "$UNIT"
check "the watcher is started again" sh -c 'sleep 3; systemctl is-active --quiet "$1" || ! systemctl is-failed --quiet "$1"' sh "$UNIT-watch"
stop_watched; tunnel_down

# Another interface under the name, not NetworkManager's: the engine is shut in
# and stopped for it within three seconds, with no flush needed; and a flush
# afterwards finds nothing to let out. With another number not one packet goes
# out of it. With the same number again, which only a program with root's rights
# can ask for, the lock's rules can't tell it until the watcher has looked: what
# left in that moment is counted and reported.
taken() { # "what" number-at-start
  tunnel_up "$2"; routes tunnel; bound
  start_watched
  check "engine answers" wait_rpc
  traffic 3
  start_captures taken
  tunnel_down; tunnel_up; routes tunnel
  sudo systemctl daemon-reload
  sleep 3
  stop_captures
  check "$1: the engine is shut in and being stopped within 3 s" \
    sh -c 'sudo ip netns exec "$1" nft list chain inet echo_torrent judge | grep -q "meta priority ecec:1 drop" && [ "$(systemctl show -p ActiveState --value "$2")" != active ]' sh "$NS" "$UNIT"
  check "$1: and the reason is there for Echo" test -s "/run/echo-torrent-lock/$UNIT.service/stopped"
  if [[ $2 == "$HOST_INDEX" ]]; then
    echo "  info $1: $(packets taken surfshark0) packets out of it before the watcher shut the lock"
  else
    check "$1: nothing out of it ($(packets taken surfshark0))" none taken surfshark0
  fi
  check "$1: nothing on the second interface ($(packets taken leak0))" none taken leak0
  start_captures after
  ns nft flush ruleset
  sleep 3
  stop_captures
  check "$1: nothing from then on, a flush included ($(packets after surfshark0))" none after surfshark0
  check "$1: stopped" gone "$UNIT"
  stop_watched; tunnel_down
}
echo "12. Another interface takes the name under the watcher"
taken "another number" 901
taken "the same number again" "$HOST_INDEX"
# systemd does not bring it back by itself (RestartSec is half a minute).
sleep 32
check "it stays stopped" test "$(state "$UNIT")" != active

# Run anywhere but a service's own cgroup, drop must close nothing: from the
# root's, or with none, "this unit's sockets" would be every socket on the
# machine. Run in the test's namespace, so a failure closes nothing real.
echo "13b. drop outside a service's cgroup"
ns python3 -I -c 'import socket, time
s = socket.socket(); s.bind(("127.0.0.1", 4545)); s.listen()
c = socket.create_connection(("127.0.0.1", 4545)); k = s.accept(); time.sleep(120)' &
holder=$!
sleep 1
open_sockets() { ns ss -Htn state established "( sport = :4545 or dport = :4545 )" | wc -l; }
check "a connection to lose ($(open_sockets))" test "$(open_sockets)" = 2
tool_path="$T/destdir/usr/lib/echo-torrent/engine-lock"
check "from the root cgroup it refuses" \
  sh -c '! sudo sh -c '"'"'echo $$ >/sys/fs/cgroup/cgroup.procs && exec ip netns exec "$0" "$1" drop'"'"' "$1" "$2"' sh "$NS" "$tool_path"
check "and from a scope's, which is no service" \
  sh -c '! sudo systemd-run --quiet --scope ip netns exec "$1" "$2" drop' sh "$NS" "$tool_path"
check "the connection is still there ($(open_sockets))" test "$(open_sockets)" = 2
sudo pkill -P "$holder" 2>/dev/null; sudo kill "$holder" 2>/dev/null

# What can't be closed is said, not passed over.
echo "13c. drop when closing fails"
mkdir -p "$W/noss"
for tool in sed rm mkdir flock; do ln -s "$(command -v "$tool")" "$W/noss/$tool"; done
ln -s "$(command -v false)" "$W/noss/ss"
said="$(sudo systemd-run --quiet --wait --pipe --collect --unit="$UNIT-load" -p "NetworkNamespacePath=/run/netns/$NS" \
  -E "PATH=$W/noss" "$tool_path" drop 2>&1)"; code=$?
check "it fails" test "$code" -ne 0
check "and says so" grep -q "couldn't close" <<<"$said"

echo "13. No lock, no engine"
# A second ExecStartPre's failure is what a failing load is to systemd.
tunnel_up; routes tunnel; bound
properties="$(unit_properties "$HOME_DIR")"
chmod -x "$T/destdir/usr/lib/echo-torrent/engine-lock"
start_kept "$HOME_DIR" "$properties" 2>/dev/null
sleep 2
check "the engine doesn't start" test "$(state "$UNIT")" != active
stop_unit; tunnel_down
check "a tunnel that isn't WireGuard is named as such in the log" \
  sh -c 'sudo journalctl -u "$1" --since "-30 min" | grep -q "isn.t a WireGuard tunnel"' sh "$UNIT"

# A real WireGuard tunnel with a mark of its own: its encrypted packets leave by
# the wire below with the engine's socket, and must be let by.
if command -v wg >/dev/null; then
  echo "14. Through a WireGuard tunnel"
  SEED_NS="$NS-peer"
  sudo ip netns add "$SEED_NS"
  sudo ip -n "$SEED_NS" link set lo up
  sudo ip -n "$NS" link add up0 type veth peer name wire0 netns "$SEED_NS"
  sudo ip -n "$NS" addr add 203.0.113.2/24 dev up0
  sudo ip -n "$NS" link set up0 up
  sudo ip -n "$SEED_NS" addr add 203.0.113.1/24 dev wire0
  sudo ip -n "$SEED_NS" link set wire0 up
  (umask 077; wg genkey >"$W/here.key"; wg genkey >"$W/there.key")
  sudo ip -n "$NS" link add surfshark0 index "$HOST_INDEX" type wireguard
  sudo ip -n "$SEED_NS" link add wg0 type wireguard
  ns wg set surfshark0 private-key "$W/here.key" fwmark 0xcc17 \
    peer "$(wg pubkey <"$W/there.key")" endpoint 203.0.113.1:51820 allowed-ips 0.0.0.0/0
  sudo ip netns exec "$SEED_NS" wg set wg0 private-key "$W/there.key" listen-port 51820 \
    peer "$(wg pubkey <"$W/here.key")" allowed-ips 10.14.0.2/32
  sudo ip -n "$NS" addr add 10.14.0.2/16 dev surfshark0
  sudo ip -n "$NS" link set surfshark0 up
  sudo ip -n "$SEED_NS" link set wg0 up
  routes tunnel; bound
  start_unit "$HOME_DIR"
  check "engine answers" wait_rpc
  traffic
  got=$(sudo ip netns exec "$SEED_NS" wg show wg0 transfer | awk '{print $2}')
  check "the engine's packets arrive through it ($got bytes)" test "${got:-0}" -gt 1000
  stop_unit

  echo "14b. The VPN's server changes under the running engine"
  start_watched
  check "engine answers" wait_rpc
  sudo ip -n "$SEED_NS" addr add 203.0.113.11/24 dev wire0
  sudo ip netns exec "$SEED_NS" nft -f - <<'NFT'
table ip moved {
  chain in { type filter hook input priority 0; ip daddr 203.0.113.1 udp dport 51820 drop; }
  # Nor may it speak from the old one, or WireGuard would follow it back.
  chain out { type filter hook output priority 0; ip saddr 203.0.113.1 udp sport 51820 drop; }
}
NFT
  ns wg set surfshark0 peer "$(wg pubkey <"$W/there.key")" endpoint 203.0.113.11:51820
  for _ in $(seq 1 20); do ns nft list table inet echo_torrent | grep -q 203.0.113.11 && break; sleep 0.5; done
  check "the lock lets the new address by" sh -c 'sudo ip netns exec "$1" nft list table inet echo_torrent | grep -q 203.0.113.11' sh "$NS"
  check "and the old one no longer" sh -c '! sudo ip netns exec "$1" nft list table inet echo_torrent | grep -q "203.0.113.1 "' sh "$NS"
  before=$(sudo ip netns exec "$SEED_NS" wg show wg0 transfer | awk '{print $2}')
  traffic
  got=$(sudo ip netns exec "$SEED_NS" wg show wg0 transfer | awk '{print $2}')
  check "the engine's packets arrive at the new one ($((got - before)) bytes)" test "$((got - before))" -gt 1000
  check "the engine was not touched" test "$(state "$UNIT")" = active
  stop_watched
  sudo ip netns exec "$SEED_NS" nft delete table ip moved

  # Under the tunnel's mark and from the port WireGuard sends from, or to the
  # peer's own port, only the peer's address and port together are let by. The
  # engine can't mark its packets, so a rule does; and systemd's restriction is
  # taken off, which would hide the lock.
  echo "15. A marked packet of the engine's that isn't WireGuard's"
  ns nft -f - <<'NFT'
table inet marker { chain out { type filter hook output priority -300; meta l4proto udp udp dport { 4444, 51820 } meta mark set 0xcc17; }; }
NFT
  marked='import signal, socket, sys, time
signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))
for to in (("203.0.113.50", 51820), ("203.0.113.1", 4444), ("203.0.113.50", 4444)):
    for _ in range(3):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try: s.sendto(b"not wireguard", to)
        except OSError: pass
    time.sleep(0.2)
time.sleep(600)'
  port=$(ns wg show surfshark0 listen-port)
  properties="$(unit_properties "$HOME_DIR")"
  code="exec(__import__('base64').b64decode('$(base64 -w0 <<<"$marked")'))"
  properties="$(sed "s|^ExecStart=.*|ExecStart=/usr/bin/python3 -I -c $code|" <<<"$properties")"
  sudo ip netns exec "$NS" tcpdump -Z "$(id -un)" -n -U -i up0 -w "$W/marked-up0.pcap" 2>/dev/null &
  captures+=($!)
  sleep 1
  start_kept "$HOME_DIR" "$properties" 'ExecStartPre=*engine-check' RestrictNetworkInterfaces
  sleep 3
  stop_captures
  check "nothing to another address or port ($(packets marked up0 'dst host 203.0.113.50 or dst port 4444'), WireGuard on $port)" \
    none marked up0 "dst host 203.0.113.50 or dst port 4444"
  ns nft delete table inet marker
  stop_unit; tunnel_down

  echo "16. A WireGuard tunnel and no wg to ask about it"
  # The lock's loader, run in a service of its own, with and without wg to find.
  mkdir -p "$W/nowg"
  for tool in sed ip mkdir rm od tr nft mv awk flock timeout; do ln -s "$(command -v "$tool")" "$W/nowg/$tool"; done
  sudo ip -n "$NS" link add surfshark0 index "$HOST_INDEX" type wireguard
  sudo ip -n "$NS" link set surfshark0 up
  load_lock() { # [systemd-run options]
    sudo systemd-run --quiet --wait --pipe --collect --unit="$UNIT-load" -p "NetworkNamespacePath=/run/netns/$NS" "$@" \
      "$T/destdir/usr/lib/echo-torrent/engine-lock" load 2>&1
  }
  check "with wg, a tunnel with no peer is locked" load_lock
  said="$(load_lock -E "PATH=$W/nowg")"; code=$?
  check "without it the lock is not loaded" test "$code" -ne 0
  check "and it says what is missing" grep -q "install wireguard-tools" <<<"$said"
  sudo rm -rf "/run/echo-torrent-lock/$UNIT-load.service"
  tunnel_down
  sudo ip -n "$NS" link del up0; sudo ip netns del "$SEED_NS"
else
  echo "14-16. Through a WireGuard tunnel: skipped, no wg here to make one"
fi

echo "failures: $failures"
exit $((failures > 0))
