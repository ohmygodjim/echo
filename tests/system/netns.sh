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
  mountpoint -q "$T/media" || { sudo mount --bind "$T/media" "$T/media" && sudo mount --make-shared "$T/media"; } || return 1
  # /run/netns has to be mounted before this mount namespace is left, or what is
  # made in it (the test's namespace) is missing for systemd: on a fresh boot.
  sudo ip netns add "$NS" && sudo ip netns del "$NS" || return 1
  exec sudo unshare -m --propagation unchanged sh -c '
    media=$1 uid=$2 gid=$3; shift 3
    mount --make-slave / && mount --rbind "$media" /media || exit 1
    if grep -q " /media " /proc/1/mountinfo; then echo "/media leaked to the host" >&2; exit 1; fi
    exec setpriv --reuid="$uid" --regid="$gid" --init-groups env "$@"' \
    sh "$T/media" "$(id -u)" "$(id -g)" HOME="$HOME" PATH="$PATH" ECHO_TEST_MEDIA="$T/media" \
    ECHO_TEST_DIR="$T" ECHO_TEST_NS="$NS" ECHO_TEST_UNIT="$UNIT" ECHO_TEST_DM="${ECHO_TEST_DM:-echo-test-yank}" bash "$(realpath "$0")"
}

unmount_private_media() {
  local media="${ECHO_TEST_MEDIA:-$T/media}"
  if mountpoint -q "$media" 2>/dev/null; then
    sudo umount -l "$media" 2>/dev/null || true
  fi
}

ns() { sudo ip netns exec "$NS" "$@"; }
# As the user, inside the namespace.
as_user() { sudo ip netns exec "$NS" setpriv --reuid="$(id -u)" --regid="$(id -g)" --init-groups env "$@"; }

make_namespace() {
  sudo ip netns del "$NS" 2>/dev/null || true
  sudo nsenter -t 1 -m ip netns add "$NS"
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

# A function of the shipped root helper, or a line of it, taken as it is.
lock_function() { sed -n "/^$1() {/,/^}/p" "$REPO/share/system/echo-lock"; }
# Runs functions of echo-lock's here, for this user and HOME: lock_part HOME script
lock_part() {
  (
    home="$1" user="$(id -un)" root="" never=echo-none-never-exists
    F_DOWNLOADS="" F_FILMS=""
    as_user() { "$@"; }
    for name in own_paths writable_folders folders_text stub_path dropin_text resolv_text mounted_on place_of; do
      eval "$(lock_function "$name")"
      declare -F "$name" >/dev/null || { echo "echo-lock has no $name" >&2; exit 1; }
    done
    eval "$(sed -n "/^place_form=/,/}'\$/p" "$REPO/share/system/echo-lock")"
    config="$home/.config/echo-torrent/echo-torrent.json"
    if [[ -f $config ]]; then
      F_DOWNLOADS="$(jq -r '.downloadDir // ""' "$config")"
      F_FILMS="$(jq -r '.moviesDir // ""' "$config")"
    fi
    [[ -n $F_DOWNLOADS ]] || F_DOWNLOADS="$home/Downloads"
    eval "$2"
  )
}

# The unit's properties: the [Service] lines of the shipped template, then those
# of the two drop-ins echo-lock writes (made by its own functions), with what a
# test run needs rewritten. Left out, as only the real unit name can run them:
# the VPN check and confirm before the start and the drop after it (echo-lock
# refuses any other cgroup), so the lock's nftables table isn't loaded here;
# killswitch.sh covers those on the installed unit.
# unit_properties HOME
unit_properties() {
  local home="$1"
  local bin="${ECHO_TEST_BINARY:-$REPO/build/echo-torrent}"
  local engine="${ECHO_TEST_ENGINE:-$REPO/build/engine/echo-torrent-engine}"
  local engine_dir="$home/.config/echo-torrent/engine"
  local user; user="$(id -un)"
  local template="$REPO/share/system/echo-torrent-engine@.service"
  local held='{}' folders path place now servers="162.252.172.57 149.154.159.92" line source target
  mkdir -p "$T"
  # What hold_folders records at each start: what each folder is on, or nothing.
  folders="$(lock_part "$home" 'writable_folders; own_paths')" || return 1
  while IFS= read -r path; do
    now=""
    if [[ -e $path ]]; then
      place="$(lock_part "$home" "place_of $(printf '%q' "$path")")" || return 1
      now="$(jq -r '.dev + " " + .sub' <<<"$place")"
    fi
    held="$(jq -c --arg path "$path" --arg now "$now" '.[$path] = $now' <<<"$held")"
  done <<<"$folders"
  sudo install -d -m 0755 "$T/record"
  jq -cn --argjson held "$held" '{mounts: $held}' |
    sudo install -m 0644 -o root -g root /dev/stdin "$T/record/held.json"
  printf '{"schema":1,"name":"surfshark0","kind":"wireguard","ifindex":%s,"v4":"10.14.0.2","state":"locked","table":true}\n' \
    "$HOST_INDEX" | sudo install -m 0644 -o root -g root /dev/stdin "$T/record/tunnel.json"
  jq -cn --arg writable "$(lock_part "$home" writable_folders)" '{writable: ($writable | split("\n"))}' >"$T/folders.json"
  lock_part "$home" "resolv_text '$servers'" >"$T/resolv.conf"

  sed -n '/^\[Service\]/,/^\[Install\]/p' "$template" |
    grep -E '^[A-Za-z]+=' |
    grep -vE '^BindReadOnlyPaths=/run/systemd/|^ExecStartPre=\+/usr/bin/systemctl restart echo-torrent-verify@|^ExecStartPre=\+/usr/lib/echo-torrent/echo-lock |^ExecStopPost=\+/usr/lib/echo-torrent/echo-lock |^ExecStopPost=-\+/usr/bin/systemctl stop echo-torrent-verify@' |
    sed -e "s|^User=%i\$|User=$user|" \
        -e "s|^RuntimeDirectory=echo-torrent-engine/%i\$|RuntimeDirectory=$UNIT|" \
        -e "s|/usr/bin/echo-torrent|$bin|g" \
        -e "s|/usr/lib/echo-torrent/echo-torrent-engine|$engine|g" \
        -e "s|\${ECHO_ENGINE_DIR}|$engine_dir|g" \
        -e "s|^BindReadOnlyPaths=/run/echo-torrent/%i\$|BindReadOnlyPaths=$T/record:/run/echo-torrent/$user|" \
        -e "s|%i|$user|g"
  # The drop-ins. In a private /media (private_media) the unit, which systemd
  # makes outside it, is given each folder from where it really is.
  while IFS= read -r line; do
    [[ $line == [A-Za-z]*=* && $line != ConditionPathExists=* ]] || continue
    if [[ -n ${ECHO_TEST_MEDIA:-} && $line == 'BindPaths="-/media/'* ]]; then
      source="${line#BindPaths=\"-}" source="${source%\"}" target="$source"
      # Two words, or systemd reads source:target as one missing path.
      line="BindPaths=\"-$ECHO_TEST_MEDIA${source#/media}\":\"$target\""
    fi
    echo "$line"
  done < <(lock_part "$home" 'folders_text; dropin_text surfshark0 10.14.0.2 "'"$servers"'"' |
    sed -e "s|/etc/echo-torrent/$user/resolv.conf:|$T/resolv.conf:|")
  # The harness's own: what a build tree in a home needs that /usr has already.
  echo "BindReadOnlyPaths=$T/folders.json:/etc/echo-torrent/$user/folders.json"
  echo "BindReadOnlyPaths=$bin"
  echo "BindReadOnlyPaths=$engine"
  [[ $engine == /usr/lib/* ]] || echo "ExecPaths=$engine"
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
  # shellcheck disable=SC2086
  sudo systemd-run --quiet --collect --unit="$UNIT" -p "NetworkNamespacePath=/run/netns/$NS" "${args[@]}" -- $exec
}
stop_unit() {
  sudo systemctl stop "$UNIT" 2>/dev/null || true
  sudo systemctl reset-failed "$UNIT" 2>/dev/null || true
  # Root's stand-in record, which a test's own cleanup couldn't remove.
  sudo rm -rf "${T:?}/record"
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
