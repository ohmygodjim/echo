# Shared by the system tests: a network namespace with a stand-in tunnel and a
# second interface to leak to, and the engine's unit run in it as shipped,
# under a test name. Source it. Needs sudo for the namespace and the unit; the
# real VPN, network and /etc are never touched.
#
# systemd turns the unit's interface names into numbers in the host's
# namespace, so the stand-in tunnel is given the host's number for surfshark0.
# The host therefore needs an interface of that name (it is only looked at).

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
T="${ECHO_TEST_DIR:-$HOME/.cache/echo-engine-test}"
NS="${ECHO_TEST_NS:-echo-test}"
UNIT="${ECHO_TEST_UNIT:-echo-torrent-engine-test}"
PEER_ADDR=198.51.100.3 # who is at the far end of tunnel_with_peer
. "$REPO/tests/system/guard.sh"
refuse_real "$UNIT" "$T" "/run/$UNIT/rpc.sock" || exit 1
HOST_INDEX="$(ip -o link show surfshark0 | cut -d: -f1)"
[[ -n $HOST_INDEX ]] || { echo "needs a surfshark0 on the host to take its number from" >&2; exit 1; }

# Runs the calling script again in a mount namespace of its own, where a folder
# under $T stands in for /media. Drives are mounted there under their usual
# names; the host's /media is not touched, and a unit is given the folder as its
# /media. Only "/" is made a slave, so what is mounted on the folder (on /tmp or
# /home) still reaches the host and the unit.
private_media() {
  [[ -z ${ECHO_TEST_MEDIA:-} ]] || return 0
  mkdir -p "$T/media"
  exec sudo unshare -m --propagation unchanged sh -c '
    media=$1 uid=$2 gid=$3; shift 3
    mount --make-slave / && mount --rbind "$media" /media || exit 1
    if grep -q " /media " /proc/1/mountinfo; then echo "/media leaked to the host" >&2; exit 1; fi
    exec setpriv --reuid="$uid" --regid="$gid" --init-groups env "$@"' \
    sh "$T/media" "$(id -u)" "$(id -g)" HOME="$HOME" PATH="$PATH" ECHO_TEST_MEDIA="$T/media" \
    ECHO_TEST_DIR="$T" ECHO_TEST_NS="$NS" ECHO_TEST_UNIT="$UNIT" ECHO_TEST_DM="${ECHO_TEST_DM:-echo-test-yank}" bash "$(realpath "$0")"
}

ns() { sudo ip netns exec "$NS" "$@"; }
# As the user, inside the namespace.
as_user() { sudo ip netns exec "$NS" setpriv --reuid="$(id -u)" --regid="$(id -g)" --init-groups env "$@"; }

make_namespace() {
  # The lock's watcher unit makes this folder, and the engine's unit binds it.
  sudo install -d -m 0755 /run/echo-torrent-lock
  sudo ip netns add "$NS"
  sudo ip -n "$NS" link set lo up
  sudo ip -n "$NS" link add leak0 index 900 type dummy
  sudo ip -n "$NS" addr add 192.0.2.2/24 dev leak0
  sudo ip -n "$NS" addr add 2001:db8:1::2/64 dev leak0 nodad
  sudo ip -n "$NS" link set leak0 up
}

# tunnel_up [index]
tunnel_up() {
  sudo ip -n "$NS" link add surfshark0 index "${1:-$HOST_INDEX}" type dummy
  sudo ip -n "$NS" addr add 10.14.0.2/16 dev surfshark0
  sudo ip -n "$NS" addr add fd7a:5f5f:5f5f::2/64 dev surfshark0 nodad
  sudo ip -n "$NS" link set surfshark0 up
}
tunnel_down() { sudo ip -n "$NS" link del surfshark0; }
# A tunnel with someone at the far end, in a namespace of its own: what is sent
# within one namespace goes over loopback, which the engine's unit is shut out of.
tunnel_with_peer() {
  SEED_NS="$NS-peer"
  sudo ip netns add "$SEED_NS"
  sudo ip -n "$SEED_NS" link set lo up
  sudo ip -n "$NS" link add surfshark0 index "$HOST_INDEX" type veth peer name seed0 netns "$SEED_NS"
  sudo ip -n "$NS" addr add 10.14.0.2/16 dev surfshark0
  sudo ip -n "$NS" link set surfshark0 up
  sudo ip -n "$SEED_NS" addr add 10.14.0.3/16 dev seed0
  sudo ip -n "$SEED_NS" link set seed0 up
  # The far end as the engine sees it: a public address, since it is let to talk
  # to nothing private.
  sudo ip -n "$SEED_NS" addr add "$PEER_ADDR/32" dev seed0
  sudo ip -n "$NS" route add "$PEER_ADDR/32" dev surfshark0 src 10.14.0.2
}

# routes leak|tunnel: which interface the default routes prefer.
routes() {
  local tunnel=100 leak=200
  [[ $1 == leak ]] && { tunnel=200; leak=100; }
  for v in -4 -6; do
    while sudo ip -n "$NS" $v route del default 2>/dev/null; do :; done
    sudo ip -n "$NS" $v route add default dev leak0 metric $leak
    if sudo ip -n "$NS" link show surfshark0 >/dev/null 2>&1; then
      sudo ip -n "$NS" $v route add default dev surfshark0 metric $tunnel
    fi
  done
}

# The unit's [Service] lines, filled in by the installer itself, as properties.
# unit_properties HOME
unit_properties() {
  local home="$1"
  rm -rf "$T/destdir"
  DESTDIR="$T/destdir" HOME="$home" "$REPO/bin/install-system" --yes --binary "${ECHO_TEST_BINARY:-$REPO/build/echo-torrent}" >/dev/null
  sed -n '/^\[Service\]/,/^\[Install\]/p' "$T/destdir/etc/systemd/system/echo-torrent-engine.service" |
    grep -E '^[A-Za-z]+=' |
    sed -e "s|^BindReadOnlyPaths=/etc/echo-torrent/resolv.conf|BindReadOnlyPaths=$T/destdir/etc/echo-torrent/resolv.conf|" \
        -e "s|^RuntimeDirectory=echo-torrent-engine\$|RuntimeDirectory=$UNIT|" \
        -e "s|+/usr/lib/echo-torrent/engine-lock|+$T/destdir/usr/lib/echo-torrent/engine-lock|"
  # An installed Echo's list of folders is not the test's: the test's own is
  # put over it. Only where there is one, or systemd would make it.
  [[ ! -e /etc/echo-torrent/folders.json ]] ||
    echo "BindReadOnlyPaths=$T/destdir/etc/echo-torrent/folders.json:/etc/echo-torrent/folders.json"
}

# start_unit HOME [property to drop...]  A property is named (RestrictNetworkInterfaces)
# or, where it comes more than once, matched whole ('ExecStartPre=*engine-check').
start_unit() {
  local home="$1"; shift
  start_kept "$home" "$(unit_properties "$home")" "$@"
}
# The same from properties already made, with the files they name left as they are.
start_kept() { # home properties [property to drop...]
  local home="$1" properties="$2"; shift 2
  local args=() exec="" line drop
  while IFS= read -r line; do
    for drop in "$@"; do [[ $line == "$drop="* || $line == $drop ]] && continue 2; done
    case "$line" in
      ExecStart=*) exec="${line#ExecStart=}" ;;
      User=*) args+=(-p "$line" -p "Environment=HOME=$home") ;;
      *) args+=(-p "$line") ;;
    esac
  done <<<"$properties"
  [[ -z ${ECHO_TEST_MEDIA:-} ]] || args+=(-p "BindPaths=$ECHO_TEST_MEDIA:/media")
  # shellcheck disable=SC2086
  sudo systemd-run --quiet --collect --unit="$UNIT" -p "NetworkNamespacePath=/run/netns/$NS" "${args[@]}" -- $exec
}
stop_unit() {
  sudo systemctl stop "$UNIT" 2>/dev/null || true
  sudo systemctl reset-failed "$UNIT" 2>/dev/null || true
}

# A config folder for a throwaway engine under HOME.
# make_settings HOME DOWNLOADS BIND4 BIND6 [extra json]
make_settings() {
  local dir="$1/.config/echo-torrent/engine"
  mkdir -p "$dir" "$2"
  cat >"$dir/settings.json" <<EOF
{"rpc-enabled":true,"rpc-bind-address":"unix:/run/$UNIT/rpc.sock","rpc-socket-mode":"0600",
 "rpc-authentication-required":false,"bind-address-ipv4":"$3","bind-address-ipv6":"$4","peer-port":51415,
 "peer-port-random-on-start":false,"lpd-enabled":false,"port-forwarding-enabled":false,"download-dir":"$2",
 "incomplete-dir-enabled":false,"preallocation":1,"rename-partial-files":true${5:+,$5}}
EOF
}
