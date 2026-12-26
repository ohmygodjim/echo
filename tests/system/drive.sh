# Shared by the fill and drive tests: a loop-mounted exFAT drive, the app's own
# window and helper against a throwaway daemon, all inside the test namespace.
# Source it after netns.sh. Needs sudo for the namespace and the mount.

W="$T/run"
HOME_DIR="$W/home"
CONFIG="$HOME_DIR/.config/echo-torrent"
SOCK="$CONFIG/rpc.sock"
IMG="$T/exfat.img"
MNT="${ECHO_TEST_MNT:-$T/mnt}"
DL="$MNT/Downloads"
SRC="$T/src"
PEER="$REPO/tests/system/peer.py"
IN_NS_ENV=() # more for the environment of what in_ns runs
APP="$REPO/build/echo-torrent"
SIZE=$((1200 * 1000 * 1000))
failures=0
check() { # check "what" command...
  local what="$1"; shift
  if "$@"; then echo "  ok   $what"; else echo "  FAIL $what"; failures=$((failures + 1)); fi
}

mount_drive() { sudo mount -o loop,uid="$(id -u)",gid="$(id -g)" "$IMG" "$MNT"; }
make_drive() {
  mkdir -p "$T" "$MNT"
  mountpoint -q "$MNT" && return
  [[ -f $IMG ]] || { truncate -s 8G "$IMG" && mkfs.exfat -q -L ECHOTEST "$IMG" >/dev/null; }
  mount_drive
}

# make_source NAME BYTES: random content, its .torrent and the seeder's notes.
make_source() {
  mkdir -p "$SRC"
  [[ -f $SRC/$1 && $(stat -c %s "$SRC/$1") == "$2" && -f $SRC/$1.torrent ]] && return
  head -c "$2" /dev/urandom >"$SRC/$1"
  python3 -I "$PEER" make "$SRC/$1" >/dev/null
}
hash_of() { python3 -I -c 'import hashlib,sys; print(hashlib.sha1(open(sys.argv[1],"rb").read()).hexdigest())' "$SRC/$1.info"; }

in_ns() { # in_ns pidfile command...
  local pidfile="$1"; shift
  sudo ip netns exec "$NS" setpriv --reuid="$(id -u)" --regid="$(id -g)" --init-groups \
    env "${IN_NS_ENV[@]}" HOME="$HOME_DIR" ECHO_APP_CONFIG_DIR="$CONFIG" ECHO_APP_SERVICE=echotorrent.SystemTest.p$$ \
    QT_QPA_PLATFORM=offscreen XDG_CONFIG_HOME="$HOME_DIR/.config" XDG_STATE_HOME="$HOME_DIR/.local/state" \
    XDG_DATA_HOME="$HOME_DIR/.local/share" sh -c 'echo $$ >"$0"; exec "$@"' "$pidfile" "$@"
}

helper_pid() { pgrep -f "^$APP prepare\$" | head -1; }
window_up() { [[ -s $W/window.pid ]] && kill -0 "$(cat "$W/window.pid")" 2>/dev/null; }
# Starts the window with these to add, or hands them to the one running.
open_window() {
  if window_up; then
    in_ns "$W/hand.pid" "$APP" open "$@" >>"$W/window.log" 2>&1
  else
    in_ns "$W/window.pid" "$APP" open "$@" >>"$W/window.log" 2>&1 &
    sleep 1
  fi
}
close_window() { window_up && kill "$(cat "$W/window.pid")"; sleep 1; }
cli() { in_ns "$W/cli.pid" "$APP" "$@" 2>>"$W/cli.log"; }

rpc() { in_ns "$W/rpc.pid" python3 -I "$PEER" rpc "$SOCK" "$@"; }
# t HASH FIELD: one field of one torrent, as JSON.
t() {
  rpc torrent_get "{\"ids\":[\"$1\"],\"fields\":[\"$2\"]}" |
    python3 -I -c 'import json,sys; r=json.load(sys.stdin)["result"]["torrents"]; print(json.dumps(r[0][sys.argv[1]]) if r else "gone")' "$2"
}
# row HASH FIELD: the same from the app's `status --json`.
row() {
  cli status --json |
    python3 -I -c 'import json,sys
for t in json.load(sys.stdin)["torrents"]:
    if t["hash"] == sys.argv[1]: print(t[sys.argv[2]])' "$1" "$2"
}
# until_true SECONDS command...
until_true() {
  local end=$((SECONDS + $1)); shift
  while ((SECONDS < end)); do "$@" && return 0; sleep 0.2; done
  return 1
}
is() { [[ $(t "$1" "$2") == "$3" ]]; }
part_over() { [[ $(stat -c %s "$1" 2>/dev/null || echo 0) -gt $2 ]]; }
size_of() { stat -c %s "$1" 2>/dev/null || echo 0; }

start_daemon() {
  in_ns "$W/daemon.pid" "$REPO/build/engine/echo-torrent-engine" -f --no-portmap -g "$CONFIG/engine" --log-level=warn >>"$W/daemon.log" 2>&1 &
  until_true 20 rpc session_get >/dev/null 2>&1
}
stop_daemon() {
  [[ -s $W/daemon.pid ]] || return 0
  local pid; pid=$(cat "$W/daemon.pid")
  kill "$pid" 2>/dev/null
  until_true 30 test ! -d "/proc/$pid"
}

seeders=()
# seed NAME [rate] [only the first this many pieces]
seed() {
  NS="${SEED_NS:-$NS}" in_ns "$W/seed-$1.pid" python3 -I "$PEER" seed "$SRC/$1" 10.14.0.2 51415 --from $PEER_ADDR --rate "${2:-0}" --upto "${3:-0}" \
    >>"$W/seed.log" 2>&1 &
  seeders+=("$W/seed-$1.pid")
}
stop_seeders() {
  local f
  for f in "${seeders[@]}"; do [[ -s $f ]] && kill "$(cat "$f")" 2>/dev/null; rm -f "$f"; done
  seeders=()
}

set_up() {
  # One run at a time: they share the namespace and the drive.
  mkdir -p "$T"
  exec 9>"$T.lock"
  flock -n 9 || { echo "another system test is running" >&2; trap - EXIT; exit 1; }
  rm -rf "$W"; mkdir -p "$W" "$CONFIG/engine"
  make_drive
  rm -rf "$DL" "$MNT"/.Trash*; mkdir -p "$DL"
  make_namespace; tunnel_up; routes tunnel
  sudo ip -n "$NS" addr add "$PEER_ADDR/32" dev surfshark0
  printf '{"downloadDir":"%s","moviesDir":"%s","mount":"%s"}\n' "$DL" "$MNT/Movies" "$MNT" >"$CONFIG/echo-torrent.json"
  cat >"$CONFIG/engine/settings.json" <<JSON
{"rpc-enabled":true,"rpc-bind-address":"unix:$SOCK","rpc-socket-mode":"0600","rpc-authentication-required":false,
 "bind-address-ipv4":"10.14.0.2","bind-address-ipv6":"2001:db8::1","peer-port":51415,
 "peer-port-random-on-start":false,"lpd-enabled":false,"port-forwarding-enabled":false,"dht-enabled":false,
 "utp-enabled":false,"download-dir":"$DL","incomplete-dir-enabled":false,"preallocation":1,
 "rename-partial-files":true,"download-queue-enabled":false}
JSON
}

tear_down() {
  stop_seeders
  close_window
  local pid; pid=$(helper_pid); [[ -n $pid ]] && kill "$pid" 2>/dev/null
  stop_daemon
  sudo ip netns del "$NS" 2>/dev/null
  mountpoint -q "$MNT" && sudo umount "$MNT"
  [[ -n ${KEEP:-} ]] || rm -rf "${W:?}" "${SRC:?}" "${IMG:?}" "${MNT:?}" "${T:?}/destdir"
  rmdir "$T" 2>/dev/null
  rm -f "$T.lock"
}
