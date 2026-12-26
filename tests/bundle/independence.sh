#!/bin/bash
# Proves Echo needs no installed Transmission. No root, no network: everything
# happens in a user, mount and network namespace of its own, where every file
# of an installed Transmission is covered up and a made-up tunnel stands in for
# the VPN. Then, uncovered, that an installed Transmission runs beside it.
#
#   tests/bundle/independence.sh [BUILD_DIR]
#
# Needs Echo with the engine wired in (docs/engine.md), already built.
set -uo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"

if [[ ${1:-} != --inside ]]; then
  build="$(realpath "${1:-$repo/build}")"
  work="$(mktemp -d "${TMPDIR:-/tmp}/echo-torrent-independence.XXXXXX")"
  trap 'rm -rf "$work"' EXIT
  . "$repo/tests/system/guard.sh"
  refuse_real echo-torrent-engine-test "$work" "$work/home/.config/echo-torrent" || exit 1
  status=0
  for phase in hidden beside; do
    unshare --user --map-current-user --keep-caps --net --mount --pid --fork --kill-child --mount-proc \
      "$0" --inside "$phase" "$build" "$work/$phase" || status=1
  done
  exit $status
fi

# A Unix socket's path may be 107 bytes at most, and TMPDIR may be long: the
# work folder gets a short name, in this mount namespace only. (Not under /mnt
# or /media: Echo would take it for a drive, and fill there.)
mount --bind "$(dirname "$4")" /tmp || exit 1
phase=$2 build=$3 work=/tmp/$(basename "$4")
export TMPDIR=/tmp
failures=0
check() { # check "what" command...
  local what="$1"; shift
  if "$@"; then echo "  ok   $what"; else echo "  FAIL $what"; failures=$((failures + 1)); fi
}
until_true() {
  local end=$((SECONDS + $1)); shift
  while ((SECONDS < end)); do "$@" >/dev/null 2>&1 && return 0; sleep 0.3; done
  return 1
}

# Everything an installed Transmission put on this machine.
theirs=()
while IFS= read -r file; do [[ -f $file ]] && theirs+=("$file"); done < <(
  { pacman -Qlq transmission-cli transmission-gtk transmission-qt 2>/dev/null
    printf '%s\n' /usr/bin/transmission-* /usr/lib/libtransmission*; } | sort -u)

ip link set lo up
ip link add surfshark0 type dummy
ip addr add 10.14.0.2/16 dev surfshark0
ip addr add 10.14.0.3/16 dev surfshark0
ip link set surfshark0 up

export HOME="$work/home" XDG_RUNTIME_DIR="$work/run"
export XDG_CONFIG_HOME="$HOME/.config" XDG_DATA_HOME="$HOME/.local/share" XDG_STATE_HOME="$HOME/.local/state"
export XDG_CACHE_HOME="$HOME/.cache" XDG_DOWNLOAD_DIR="$HOME/Downloads" XDG_DATA_DIRS="$work/nothing"
export ECHO_APP_SERVICE=echotorrent.Independence QT_QPA_PLATFORM=offscreen TRANSMISSION_WEB_HOME=/nonexistent
unset DBUS_SESSION_BUS_ADDRESS HYPRLAND_INSTANCE_SIGNATURE WAYLAND_DISPLAY DISPLAY ECHO_APP_FAKE
config="$XDG_CONFIG_HOME/echo-torrent"
export ECHO_APP_CONFIG_DIR="$config"
dl="$HOME/Downloads" src="$work/src" sock="$config/rpc.sock" peer="$repo/tests/system/peer.py"
mkdir -p "$HOME" "$XDG_RUNTIME_DIR" "$config/engine" "$dl" "$src"
chmod 700 "$XDG_RUNTIME_DIR"

cmake --install "$build" --prefix "$work/prefix" >/dev/null || exit 1
app="$work/prefix/bin/echo-torrent"
engine="$work/prefix/lib/echo-torrent/echo-torrent-engine"
printf '{"downloadDir":"%s","moviesDir":"%s","mount":""}\n' "$dl" "$HOME/Movies" >"$config/echo-torrent.json"
cat >"$config/engine/settings.json" <<JSON
{"rpc-enabled":true,"rpc-bind-address":"unix:$sock","rpc-socket-mode":"0600","rpc-authentication-required":false,
 "bind-address-ipv4":"10.14.0.2","bind-address-ipv6":"2001:db8::1","peer-port":51415,
 "peer-port-random-on-start":false,"lpd-enabled":false,"port-forwarding-enabled":false,"dht-enabled":false,
 "pex-enabled":false,"utp-enabled":false,"download-dir":"$dl","rename-partial-files":true}
JSON

head -c $((5 * 1048576 + 7)) /dev/urandom >"$src/payload.bin"
hash=$(python3 -I "$peer" make "$src/payload.bin")

trace="$work/files.trace"
engine_pid=
start_engine() {
  # What the unit runs: the check first, then the daemon.
  "$app" engine-check || return 1
  strace -f -qq -A -o "$trace.engine" -e trace=%file \
    "$engine" -f -g "$config/engine" --log-level=warn --no-portmap >>"$work/engine.log" 2>&1 &
  engine_pid=$!
  until_true 20 rpc session_get
}
stop_engine() {
  [[ -n $engine_pid ]] || return 0
  pkill -TERM -f "^$engine " 2>/dev/null
  wait "$engine_pid" 2>/dev/null
  engine_pid=
}
rpc() { python3 -I "$peer" rpc "$sock" "$@"; }
field() {
  rpc torrent_get "{\"ids\":[\"$hash\"],\"fields\":[\"$1\"]}" |
    python3 -I -c 'import json,sys; print(json.load(sys.stdin)["result"]["torrents"][0][sys.argv[1]])' "$1"
}
is() { [[ $(field "$1" 2>/dev/null) == "$2" ]]; }
quiet() { "$@" >/dev/null 2>&1; }
shown() { # what Echo itself says of the torrent
  "$app" status --json | python3 -I -c 'import json,sys
s = json.load(sys.stdin)
print(s["engine"], *[t[sys.argv[2]] for t in s["torrents"] if t["hash"] == sys.argv[1]])' "$hash" "$1"
}
window_pid=

finish() {
  [[ -n $window_pid ]] && kill "$window_pid" 2>/dev/null
  pkill -TERM -f "^$app prepare" 2>/dev/null
  stop_engine
  [[ -n ${seeder:-} ]] && kill "$seeder" 2>/dev/null
}
trap finish EXIT

if [[ $phase == hidden ]]; then
  echo "== With every installed Transmission file covered (${#theirs[@]} files)"
  for file in "${theirs[@]}"; do mount --bind /dev/null "$file" || exit 1; done
  [[ -d /usr/share/transmission ]] && mount -t tmpfs none /usr/share/transmission
  if [[ -x /usr/bin/transmission-daemon || -s /usr/bin/transmission-daemon ]]; then echo "  FAIL not covered"; exit 1; fi
  check "the installed daemon can't be run" bash -c '! /usr/bin/transmission-daemon --version 2>/dev/null'

  check "engine starts, after Echo's own check" start_engine
  check "the engine is Echo's ($("$engine" -g /nonexistent --version 2>&1))" \
    bash -c "[[ \$(cat /proc/\$(pgrep -f '^$engine ')/comm) == echo-torrent-en ]]" # Linux keeps 15 characters
  eval "$(dbus-launch --sh-syntax 2>/dev/null)" 2>/dev/null ||
    export DBUS_SESSION_BUS_ADDRESS="$(dbus-daemon --session --fork --print-address)"
  strace -f -qq -o "$trace.app" -e trace=%file "$app" open "$src/payload.bin.torrent" >"$work/window.log" 2>&1 &
  window_pid=$!
  check "add: the window hands the torrent to the engine" until_true 40 field name
  python3 -I "$peer" seed "$src/payload.bin" 10.14.0.2 51415 --from 10.14.0.3 >"$work/seed.log" 2>&1 &
  seeder=$!
  check "download: all of it, from a local seeder" until_true 60 is percent_done 1.0
  check "the file is the seeded one" cmp -s "$src/payload.bin" "$dl/payload.bin"
  check "pause: echo-torrent pause" "$app" pause "$hash"
  check "paused" until_true 15 is status 0
  check "resume: echo-torrent resume" "$app" resume "$hash"
  check "seeding again" until_true 30 is status 6
  "$app" pause "$hash" >/dev/null
  until_true 15 is status 0
  rpc torrent_rename_path "{\"ids\":[\"$hash\"],\"path\":\"payload.bin\",\"name\":\"renamed.bin\"}" >/dev/null
  check "rename: on disk and in the list" until_true 15 test -f "$dl/renamed.bin"
  stop_engine
  check "Echo sees it stopped" bash -c "[[ \$('$app' status --json) == *'\"engine\":\"stopped\"'* ]]"
  check "restart: the engine comes back" start_engine
  check "renamed, paused and complete after it" bash -c \
    "[[ '$(field name)' == renamed.bin && '$(field status)' == 0 && '$(field percent_done)' == 1.0 ]]"
  check "Echo shows it: $(shown state 2>/dev/null)" bash -c "[[ '$(shown state 2>/dev/null)' == 'ready paused' ]]"
  finish
  trap - EXIT
  sleep 1
  # Paths only: Echo's own RPC speaks HTTP to /transmission/rpc, which is no file.
  grep -ohE '"/[^"]*"' "$trace.engine" "$trace.app" 2>/dev/null | tr -d '"' | sort -u |
    grep -i transmission | grep -vF "$repo" | grep -vF "$build" >"$work/touched"
  check "neither Echo nor the engine so much as looked for a Transmission file" test ! -s "$work/touched"
  sed 's/^/       /' "$work/touched" | head -20
else
  echo "== Beside an installed Transmission"
  if [[ ! -x /usr/bin/transmission-daemon ]]; then echo "  skipped: none is installed"; trap - EXIT; exit 0; fi
  check "Echo's engine starts" start_engine
  # With its own defaults: ~/.config/transmission-daemon, port 9091, peers on 51413.
  /usr/bin/transmission-daemon -f --no-dht --no-lpd --no-portmap >"$work/theirs.log" 2>&1 &
  other=$!
  check "the installed daemon starts with its default settings" until_true 20 bash -c 'ss -lnt | grep -q ":9091 "'
  sleep 2
  ours=$(pgrep -f "^$engine ")
  paths() { for fd in /proc/"$1"/fd/*; do readlink "$fd"; done 2>/dev/null | grep "^$work" | sort -u; }
  echo "       Echo's engine holds:"; paths "$ours" | sed "s|^$work|         |"
  echo "       the installed one:";   paths "$other" | sed "s|^$work|         |"
  check "no file in common" bash -c "[[ -z \$(comm -12 <(printf '%s\n' \"$(paths "$ours")\") <(printf '%s\n' \"$(paths "$other")\") | grep -v log) ]]"
  check "separate settings folders" test -f "$XDG_CONFIG_HOME/transmission-daemon/settings.json" -a -f "$config/engine/settings.json"
  listening() { ss -lntupH | grep "pid=$1," | awk '{print $1, $5}' | sort -u | tr '\n' ' '; }
  echo "       Echo's engine listens on: unix:rpc.sock, $(listening "$ours")"
  echo "       the installed one on:     $(listening "$other")"
  check "Echo's engine has no TCP port for control" bash -c "! ss -lntpH | grep 'pid=$ours,' | grep -q ':9091 '"
  check "different peer ports" bash -c "! ss -lntupH | grep 'pid=$ours,' | grep -q ':51413 '"
  check "both answer" bash -c "python3 -I '$peer' rpc '$sock' session_get >/dev/null && curl -s -o /dev/null http://127.0.0.1:9091/transmission/rpc"
  kill "$other"; wait "$other" 2>/dev/null
  check "stopping theirs leaves Echo's running" quiet rpc session_get
fi

((failures == 0))
