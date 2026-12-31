# Shared by the tests that need Echo as it ships: the tree's build installed to
# /usr, its own units and echo-lock unchanged, set up for a throwaway user, on a
# real WireGuard tunnel to a server in a namespace that stands for the internet:
#
#   this machine: surfshark0 (the VPN) over up0 (the physical card)
#   namespace "echo-world": wup0 (far end of up0), wgsrv (far end of the VPN)
#
# It installs, writes /etc, changes routes and flushes the firewall: a throwaway
# VM only, never a machine in use. Source it from a script; it runs as root.

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

if [[ ${ECHO_TEST_VM:-} != 1 ]] || ! systemd-detect-virt --quiet --vm; then
  echo "refusing: this test takes over the machine. Run it in a throwaway VM, with ECHO_TEST_VM=1" >&2
  exit 1
fi
((EUID == 0)) || exec sudo env ECHO_TEST_VM=1 bash "$(realpath "$0")" "$@"

TUSER=echotest
THOME=/home/$TUSER
UNIT=echo-torrent-engine@$TUSER.service
WATCH=echo-torrent-watch.service
WORLD=echo-world
RIG=/var/tmp/echo-rig
SOCK=/run/echo-torrent-engine/$TUSER/rpc.sock
CONFIG=$THOME/.config/echo-torrent
PEER=$RIG/peer.py
APP=/usr/bin/echo-torrent
# Where peers, seeders and web seeds are: a public address down the tunnel.
PEER_ADDR=93.184.216.99
dropins=/etc/systemd/system/$UNIT.d

for other in /etc/echo-torrent/*/vpn.json /etc/echo-torrent/folders.json; do
  if [[ -e $other && $other != /etc/echo-torrent/$TUSER/vpn.json ]]; then
    echo "refusing: an Echo is set up on this machine ($other)" >&2
    exit 1
  fi
done

failures=0
check() { # check "what" command...
  local what="$1"; shift
  if "$@"; then echo "  ok   $what"; else echo "  FAIL $what"; failures=$((failures + 1)); fi
}
until_true() { # seconds command...
  local end=$((SECONDS + $1)); shift
  while ((SECONDS < end)); do "$@" && return 0; sleep 0.2; done
  return 1
}

W() { ip netns exec "$WORLD" "$@"; }
as_user() {
  runuser -u "$TUSER" -- env HOME="$THOME" PATH="${USER_PATH:-/usr/bin}" QT_QPA_PLATFORM=offscreen "$@"
}

# ---- The machine and the world beyond it ---------------------------------

# Puts back what rig_up changes.
had_default="" had_surfshark=0
world_up() {
  had_default="$(ip -4 route show default dev eth0 | head -1)"
  ! ip link show surfshark0 >/dev/null 2>&1 || had_surfshark=1
  ip link del surfshark0 2>/dev/null
  ip netns del "$WORLD" 2>/dev/null
  # Nothing of this machine's own may show up as a leak: its clock, and the
  # multicast names it announces on any new link.
  systemctl stop systemd-timesyncd 2>/dev/null
  mkdir -p /run/systemd/resolved.conf.d
  printf '[Resolve]\nMulticastDNS=no\nLLMNR=no\n' >/run/systemd/resolved.conf.d/echo-rig.conf
  systemctl restart systemd-resolved
  ip route del default dev eth0 2>/dev/null
  mkdir -p "$RIG"; chmod 755 "$RIG"
  install -m 644 "$REPO/tests/system/peer.py" "$PEER"

  ip netns add "$WORLD"
  ip link add up0 type veth peer name wup0 netns "$WORLD"
  ip addr add 192.168.50.2/24 dev up0
  ip -6 addr add fd00:50::2/64 dev up0 nodad
  ip link set up0 up
  W ip link set lo up
  W ip addr add 192.168.50.1/24 dev wup0
  W ip -6 addr add fd00:50::1/64 dev wup0 nodad
  W ip link set wup0 up
  W ip link add inet0 type dummy
  W ip link set inet0 up
  local address
  for address in 1.1.1.1 8.8.8.8 93.184.216.34 129.0.0.1 162.252.172.57 149.154.159.92 9.9.9.9 \
    149.112.112.112 198.51.100.1 198.51.100.7 "$PEER_ADDR" 203.0.113.9; do
    W ip addr add "$address/32" dev inet0
  done
  W ip -6 addr add 2001:db8:f::1/128 dev inet0 nodad
  ip route add default via 192.168.50.1 dev up0 metric 100
  ip -6 route add default via fd00:50::1 dev up0 metric 100
  # The VPN's server is reached over the card, whatever is preferred.
  ip route add 198.51.100.1/32 via 192.168.50.1 dev up0
  W setsid -f dnsmasq --keep-in-foreground --no-resolv --no-hosts --bind-dynamic --address=/#/93.184.216.34 \
    --address=/#/2001:db8:f::1 </dev/null >/dev/null 2>&1

  (umask 077
   [[ -s $RIG/srv.key ]] || wg genkey >"$RIG/srv.key"
   [[ -s $RIG/cli.key ]] || wg genkey >"$RIG/cli.key")
  W ip link add wgsrv type wireguard
  W wg set wgsrv listen-port 51820 private-key "$RIG/srv.key" \
    peer "$(wg pubkey <"$RIG/cli.key")" allowed-ips 10.14.0.2/32,fd7a:5f5f:5f5f::2/128
  W ip link set wgsrv up
  W ip route add 10.14.0.2/32 dev wgsrv
  W ip -6 route add fd7a:5f5f:5f5f::2/128 dev wgsrv
}

# The VPN as its app would connect it. The key is what makes it the approved one.
tunnel_up() {
  ip link add surfshark0 type wireguard
  wg set surfshark0 private-key "$RIG/cli.key" \
    peer "$(wg pubkey <"$RIG/srv.key")" endpoint 198.51.100.1:51820 allowed-ips 0.0.0.0/0,::/0
  ip addr add 10.14.0.2/16 dev surfshark0
  ip -6 addr add fd7a:5f5f:5f5f::2/64 dev surfshark0 nodad
  ip link set surfshark0 up
  ip route add default dev surfshark0 metric 50
  ip -6 route add default dev surfshark0 metric 50
}
tunnel_down() { ip link del surfshark0; }

# prefer leak|tunnel: which way the default routes go.
prefer() {
  ip route del default via 192.168.50.1 dev up0 metric 10 2>/dev/null
  ip -6 route del default via fd00:50::1 dev up0 metric 10 2>/dev/null
  [[ $1 == leak ]] || return 0
  ip route add default via 192.168.50.1 dev up0 metric 10
  ip -6 route add default via fd00:50::1 dev up0 metric 10
}

# ---- Echo, installed and set up as it ships ------------------------------

made_user=0
install_echo() {
  local file
  cmake --install "$REPO/build" --prefix /usr >"$RIG/install.log" 2>&1 || { tail "$RIG/install.log"; exit 1; }
  systemctl daemon-reload
  for file in "$REPO"/share/system/echo-lock "$REPO"/share/system/*.service; do
    case $file in
      *.service) cmp -s "$file" "/usr/lib/systemd/system/${file##*/}" ;;
      *) cmp -s "$file" /usr/lib/echo-torrent/echo-lock ;;
    esac || { echo "installed ${file##*/} isn't the tree's" >&2; exit 1; }
  done
  cmp -s "$REPO/build/engine/echo-torrent-engine" /usr/lib/echo-torrent/echo-torrent-engine ||
    { echo "the installed engine isn't the tree's build" >&2; exit 1; }
  sha256sum "$APP" /usr/lib/echo-torrent/echo-torrent-engine /usr/lib/echo-torrent/echo-lock \
    "/usr/lib/systemd/system/echo-torrent-engine@.service" | sed 's/^/  installed /'
  if ! id "$TUSER" >/dev/null 2>&1; then
    useradd -m "$TUSER" && made_user=1 || exit 1
  fi
}

# write_settings BIND4 BIND6 DOWNLOADS
write_settings() {
  as_user mkdir -p "$CONFIG/engine" "$CONFIG/staging"
  as_user sh -c 'cat >"$0"' "$CONFIG/engine/settings.json" <<JSON
{"rpc-enabled":true,"rpc-bind-address":"unix:$SOCK","rpc-socket-mode":"0600","rpc-authentication-required":false,
 "bind-address-ipv4":"$1","bind-address-ipv6":"$2","peer-port":51415,"peer-port-random-on-start":false,
 "lpd-enabled":false,"port-forwarding-enabled":false,"download-dir":"$3","incomplete-dir-enabled":false,
 "preallocation":1,"rename-partial-files":true${EXTRA_SETTINGS:+,$EXTRA_SETTINGS}}
JSON
}

# lock_setup DOWNLOADS [FILMS]: what the window's setup card runs through pkexec.
lock_setup() {
  env SUDO_UID="$(id -u "$TUSER")" /usr/lib/echo-torrent/echo-lock setup --interface=surfshark0 \
    --downloads="$1" ${2:+"--films=$2"}
}

start_unit() {
  systemctl reset-failed "$UNIT" 2>/dev/null
  systemctl start "$UNIT"
}
stop_unit() {
  systemctl stop "$UNIT" 2>/dev/null
  systemctl reset-failed "$UNIT" 2>/dev/null
  return 0
}
engine_pid() { systemctl show -p MainPID --value "$UNIT"; }
active() { [[ $(systemctl show -p ActiveState --value "$UNIT") == active ]]; }

freeze_watcher() { systemctl kill --kill-whom=all -s STOP "$WATCH"; }
thaw_watcher() { systemctl kill --kill-whom=all -s CONT "$WATCH"; }

# A drop-in of the test's own, over the shipped unit and echo-lock's; none
# given, the unit is back as shipped.
test_dropin() {
  rm -f "$dropins/90-test.conf"
  if (($#)); then
    mkdir -p "$dropins"
    printf '%s\n' '[Service]' "$@" >"$dropins/90-test.conf"
  fi
  systemctl daemon-reload
}

rig_up() {
  exec 9>/run/echo-rig.lock
  flock -n 9 || { echo "another system test is running" >&2; exit 1; }
  journal_from="$(date '+%Y-%m-%d %H:%M:%S')"
  trap rig_exit EXIT
  trap 'exit 130' INT TERM HUP
  world_up
  install_echo
  tunnel_up
  prefer tunnel
}

# rig_exit runs the script's own cleanup first, if it has one.
rig_exit() {
  local status=$?
  trap - EXIT
  if ((failures > 0 || status > 1)); then
    echo "--- journal of the engine, the check and the watcher (last 80 lines)"
    journalctl --no-pager -o short-precise --since "$journal_from" -u "$UNIT" -u "$WATCH" \
      -u "echo-torrent-verify@$TUSER.service" | tail -80
  fi
  ! declare -F cleanup >/dev/null || cleanup
  chmod 755 /usr/lib/echo-torrent/echo-lock 2>/dev/null
  thaw_watcher 2>/dev/null
  stop_unit
  systemctl disable --now "$WATCH" 2>/dev/null
  rm -rf "$dropins" "/etc/echo-torrent" /etc/polkit-1/rules.d/49-echo-torrent.rules /run/echo-torrent \
    /etc/sudoers.d/echo-rig
  systemctl daemon-reload
  nft list tables | awk '$3 ~ /^echo_torrent_/ {print $3}' | while read -r table; do
    nft delete table inet "$table"
  done
  pkill -KILL -u "$TUSER" 2>/dev/null
  ip netns pids "$WORLD" 2>/dev/null | xargs -r kill 2>/dev/null
  ip link del surfshark0 2>/dev/null
  ip netns del "$WORLD" 2>/dev/null
  # up0 goes with the namespace.
  [[ -z $had_default ]] || ip route replace $had_default
  if ((had_surfshark)); then
    ip link add surfshark0 type dummy && ip link set surfshark0 up
  fi
  if ((made_user)); then
    sleep 1
    userdel -r "$TUSER" 2>/dev/null
  fi
  rm -rf "${RIG:?}" /run/systemd/resolved.conf.d/echo-rig.conf
  systemctl restart systemd-resolved
  systemctl start systemd-timesyncd 2>/dev/null
  exit "$status"
}
