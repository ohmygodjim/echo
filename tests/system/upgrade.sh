#!/bin/bash
# Upgrading an installed Echo with "cmake --install" and "update --finish": a
# copy of an older release is installed, this build goes over it, and the system
# files are declined, fail and are put back, are accepted, and are accepted and
# fail with the engine stopped. Torrents, what is paused and the settings must
# come through, with no source folder to be found.
#
#   tests/system/upgrade.sh OLD_PREFIX
#
# It needs an older Echo already installed. The first public release has none
# before it: keep a copy of an install (cmake --install build --prefix FOLDER)
# before changing the system files or the engine, and give that folder.
#
# OLD_PREFIX is where the older release is installed, ~/.local for the one you
# use: it is only read. build/ is what is upgraded to.
#
# The installed Echo sits at fixed places (/run/echo-torrent-engine, /etc/echo-torrent,
# its units, your home), and its socket is a file that no network namespace
# holds back. So everything here runs in a mount namespace whose /run and /etc
# are its own, with a home of its own; the engine is a test unit that is shown
# its own folder as /run/echo-torrent-engine. The installed engine is only asked for
# its torrents and settings, before and after, to show they didn't move.
set -uo pipefail

ME="$(realpath "$0")"
export ECHO_TEST_DIR="${ECHO_TEST_DIR:-$HOME/.cache/echo-upgrade-test}"
. "$(dirname "$ME")/netns.sh"
REAL_SOCK=/run/echo-torrent-engine/rpc.sock

if [[ ${1:-} != --inside ]]; then
  old="$(realpath "${1:?the older release\'s prefix}")"
  [[ -x $old/bin/echo-torrent && -x $old/lib/echo-torrent/echo-torrent-engine ]] || { echo "no Echo in $old"; exit 1; }
  [[ ! -e $T ]] || { echo "$T is in the way"; exit 1; }
  ! ip netns list | grep -qw "$NS" || { echo "namespace in use"; exit 1; }
  installed() { # what of the installed Echo a test could have touched
    if [[ -S $REAL_SOCK ]]; then
      for call in 'torrent_get {"fields":["hash_string","name","download_dir","status"]}' \
        'session_get {"fields":["download_dir","speed_limit_down","speed_limit_down_enabled","speed_limit_up","speed_limit_up_enabled","seed_ratio_limit","seed_ratio_limited","download_queue_size","alt_speed_enabled","peer_port"]}'; do
        timeout 20 python3 -I "$REPO/tests/system/peer.py" rpc "$REAL_SOCK" "${call%% *}" "${call#* }"
        echo
      done
      systemctl show -p MainPID -p NRestarts echo-torrent-engine.service
    fi
    stat -c '%n %y' "$HOME/.config/echo-torrent/engine/queue.json" "$HOME/.config/echo-torrent/engine/settings.json" \
      "$HOME/.config/echo-torrent/echo-torrent.json" /etc/echo-torrent/system-revision 2>/dev/null
    sha256sum /etc/systemd/system/echo-torrent-engine.service "$HOME/.config/echo-torrent/echo-torrent.json" 2>/dev/null
  }
  before="$(installed)"
  cleanup() {
    stop_unit
    sudo ip netns pids "$NS" 2>/dev/null | xargs -r sudo kill 2>/dev/null
    sleep 1
    sudo ip netns del "$NS" 2>/dev/null
    # Never through a mount: the host's /run is bound in there while it runs.
    if ! findmnt -rno TARGET | grep -q "^$T"; then sudo rm -rf "${T:?}"; fi
  }
  trap cleanup EXIT
  mkdir -p "$T/old/bin" "$T/old/lib" "$T/old/unit"
  cp "$old/bin/echo-torrent" "$T/old/bin/"
  cp -r "$old/lib/echo-torrent" "$T/old/lib/"
  sed "s|$old|$T/home/.local|g" "$old/share/systemd/user/echo-torrent-prepare.service" >"$T/old/unit/echo-torrent-prepare.service"
  make_namespace
  tunnel_up
  routes tunnel
  # sudo drops the environment: the folder and the names go with it.
  sudo env HOME="$HOME" ECHO_TEST_DIR="$T" ECHO_TEST_NS="$NS" ECHO_TEST_UNIT="$UNIT" \
    timeout 800 unshare -m --propagation private bash "$ME" --inside "$(id -u)" "$(id -g)" "$HOME"
  status=$?
  echo "The installed Echo"
  after="$(installed)"
  if [[ $before == "$after" ]]; then
    echo "  ok   torrents, settings, queue.json, units and /etc/echo-torrent are untouched"
  else
    echo "  FAIL it changed:"
    diff <(echo "$before") <(echo "$after")
    status=1
  fi
  exit "$status"
fi

# Inside, as root, in a mount namespace of its own.
uid=$2 gid=$3 their_home=$4
H=$T/home
SOCK=$REAL_SOCK # the same path, on a /run of our own: checked below
APP=$H/.local/bin/echo-torrent
failures=0
check() { local what="$1"; shift; if "$@"; then echo "  ok   $what"; else echo "  FAIL $what"; failures=$((failures + 1)); fi; }
until_true() { local end=$((SECONDS + $1)); shift; while ((SECONDS < end)); do "$@" >/dev/null 2>&1 && return 0; sleep 0.3; done; return 1; }

cp /usr/bin/systemctl "$T/systemctl.real"
mkdir -p "$T/ov" "$T/hostrun"
mount -t tmpfs tmpfs "$T/ov" && mkdir "$T/ov/up" "$T/ov/work"
mount -t overlay overlay -o "lowerdir=/etc,upperdir=$T/ov/up,workdir=$T/ov/work" /etc
mount --rbind /run "$T/hostrun"
mount -t tmpfs -o mode=755 tmpfs /run
mkdir -p /run/netns /run/systemd/system /run/systemd/resolve
mount --rbind "$T/hostrun/netns" /run/netns
[[ ! -d $T/hostrun/systemd/resolve ]] || mount --rbind "$T/hostrun/systemd/resolve" /run/systemd/resolve
for entry in "$T"/hostrun/systemd/*; do
  [[ -e /run/systemd/${entry##*/} ]] || ln -s "$entry" "/run/systemd/${entry##*/}"
done
ln -s "$T/hostrun/$UNIT" /run/echo-torrent-engine
for hidden in "$T/hostrun/echo-torrent-engine" "$T/hostrun/user" "$their_home/.config/echo-torrent" \
  "$their_home/.local/state/echo-torrent" "$their_home/.local/share/echo-torrent-release" \
  "$their_home/.config/systemd" "$their_home/.local/share/systemd"; do
  [[ ! -d $hidden ]] || mount -t tmpfs -o mode=000 tmpfs "$hidden"
done
# Nothing is started unless every one of those holds.
isolated() {
  [[ $(findmnt -no FSTYPE /etc | tail -1) == overlay && $(findmnt -no FSTYPE /run | tail -1) == tmpfs ]] &&
    [[ $(readlink /run/echo-torrent-engine) == "$T/hostrun/$UNIT" && ! -e $T/hostrun/echo-torrent-engine/rpc.sock ]] &&
    [[ -z $(ls -A "$their_home/.config/echo-torrent" 2>/dev/null) ]]
}
isolated || { echo "not cut off from the installed Echo: nothing was run"; exit 1; }
rm -rf /etc/echo-torrent /etc/systemd/system/echo-torrent-engine.service \
  /etc/NetworkManager/dispatcher.d/90-echo-torrent-engine /etc/polkit-1/rules.d/49-echo-torrent-engine.rules
sed -e "s|@T@|$T|g" -e "s|@UNIT@|$UNIT|g" -e "s|@NS@|$NS|g" "$REPO/tests/system/upgrade-systemctl" >"$T/shim"
chmod 755 "$T/shim"
mount --bind "$T/shim" /usr/bin/systemctl
: >"$T/systemctl.log"
chmod 666 "$T/systemctl.log"
chown "$uid:$gid" "$T"
chmod 755 "$T"

N() {
  ip netns exec "$NS" setpriv --reuid="$uid" --regid="$gid" --init-groups env -i PATH=/usr/bin HOME="$H" \
    USER="$(id -nu "$uid")" LOGNAME="$(id -nu "$uid")" LANG=C.UTF-8 XDG_RUNTIME_DIR="$T/run" QT_QPA_PLATFORM=offscreen \
    ECHO_APP_SERVICE=echotorrent.Upgrade "$@"
}
PEER=$T/peer.py
cp "$REPO/tests/system/peer.py" "$PEER"
rpc() { N python3 -I "$PEER" rpc "$SOCK" "$@"; }

echo "1. the older release, installed"
N mkdir -p "$H/.local/bin" "$H/.local/lib" "$H/.local/share/systemd/user" "$H/.config/echo-torrent/engine" \
  "$H/Downloads" "$T/run" "$T/src"
chmod 700 "$T/run"
N cp "$T/old/bin/echo-torrent" "$APP"
N cp -r "$T/old/lib/echo-torrent" "$H/.local/lib/"
N cp "$T/old/unit/echo-torrent-prepare.service" "$H/.local/share/systemd/user/"
printf '{"downloadDir":"%s","moviesDir":"%s","mount":""}\n' "$H/Downloads" "$H/Videos/Movies" |
  N tee "$H/.config/echo-torrent/echo-torrent.json" >/dev/null
printf '%s' "{\"rpc-enabled\":true,\"rpc-bind-address\":\"unix:$SOCK\",\"rpc-socket-mode\":\"0600\",\"rpc-authentication-required\":false,
\"bind-address-ipv4\":\"10.14.0.2\",\"bind-address-ipv6\":\"fd7a:5f5f:5f5f::2\",\"peer-port\":51415,\"peer-port-random-on-start\":false,
\"lpd-enabled\":false,\"port-forwarding-enabled\":false,\"download-dir\":\"$H/Downloads\",\"incomplete-dir-enabled\":false,
\"preallocation\":1,\"rename-partial-files\":true,\"speed-limit-down\":4321,\"speed-limit-down-enabled\":true,
\"speed-limit-up\":123,\"speed-limit-up-enabled\":true,\"ratio-limit\":3.5,\"ratio-limit-enabled\":true,\"download-queue-size\":7}" |
  N tee "$H/.config/echo-torrent/engine/settings.json" >/dev/null
check "its installer runs" N "$H/.local/lib/echo-torrent/system/bin/install-system" --yes --binary "$APP" >"$T/old-install.log"
check "its engine starts" systemctl start echo-torrent-engine.service
check "and answers on the test's own socket" until_true 40 rpc session_get
check "which is the test unit's" test -S "$T/hostrun/$UNIT/rpc.sock" -a \
  "$(stat -c %d:%i /run/echo-torrent-engine/rpc.sock)" = "$(stat -c %d:%i "$T/hostrun/$UNIT/rpc.sock")"
((failures == 0)) || { echo "no engine of the test's own: stopping here"; exit 1; }

for f in seeding kept-paused half waiting; do
  head -c 3000000 /dev/urandom | N tee "$T/src/$f.bin" >/dev/null
  N python3 -I "$PEER" make "$T/src/$f.bin" >/dev/null
done
N cp "$T/src/seeding.bin" "$T/src/kept-paused.bin" "$H/Downloads/"
hash_of() { python3 -I -c 'import hashlib,sys; print(hashlib.sha1(open(sys.argv[1],"rb").read()).hexdigest())' "$T/src/$1.bin.info"; }
add() { rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$T/src/$1.bin.torrent")\"${2:+,$2}}" >/dev/null; }
add seeding
add kept-paused '"paused":true'
add half
add waiting '"paused":true'
rpc torrent_set "{\"ids\":[\"$(hash_of seeding)\"],\"download_limited\":true,\"download_limit\":99,\"seed_ratio_mode\":1,\"seed_ratio_limit\":9.5,\"labels\":[\"films\"]}" >/dev/null
rpc torrent_set "{\"ids\":[\"$(hash_of half)\"],\"sequential_download\":true,\"priority_high\":[0],\"upload_limited\":true,\"upload_limit\":55}" >/dev/null
rpc torrent_verify "{\"ids\":[\"$(hash_of kept-paused)\"]}" >/dev/null
sleep 6
snapshot() {
  rpc torrent_get '{"fields":["hash_string","name","status","download_dir","percent_done","download_limit","download_limited","upload_limit","upload_limited","seed_ratio_mode","seed_ratio_limit","priorities","wanted","labels","added_date","sequential_download"]}' |
    python3 -I -c 'import json,sys
for t in sorted(json.load(sys.stdin)["result"]["torrents"], key=lambda t: t["name"]): print(json.dumps(t, sort_keys=True))'
  rpc session_get '{"fields":["speed_limit_down","speed_limit_down_enabled","speed_limit_up","speed_limit_up_enabled","seed_ratio_limit","seed_ratio_limited","download_queue_size","download_dir","alt_speed_enabled","preallocation"]}' |
    python3 -I -c 'import json,sys; print(json.dumps(json.load(sys.stdin)["result"], sort_keys=True))'
  cat "$H/.config/echo-torrent/echo-torrent.json"
  cat "$H/.config/echo-torrent/pending.json" 2>/dev/null
}
systemctl stop echo-torrent-engine.service
# Opened while the engine is stopped: kept by Echo until it is back.
N timeout 6 "$APP" open "magnet:?xt=urn:btih:0123456789012345678901234567890123456789&dn=later" >"$T/pending.log" 2>&1
check "one torrent waits in Echo's own list" grep -q 0123456789012345 "$H/.config/echo-torrent/pending.json"
systemctl start echo-torrent-engine.service
until_true 40 rpc session_get
sleep 5
snapshot >"$T/before.txt"
cut -c1-150 "$T/before.txt"
check "four torrents before" test "$(grep -c hash_string "$T/before.txt")" = 4
pid() { "$T/systemctl.real" show -p MainPID --value "$UNIT"; }
active() { [[ $("$T/systemctl.real" show -p ActiveState --value "$UNIT") == active ]]; }
unchanged() {
  until_true 40 rpc session_get && sleep 5 && snapshot >"$T/now.txt" && diff "$T/before.txt" "$T/now.txt"
}
root_files() {
  sha256sum /etc/systemd/system/echo-torrent-engine.service /etc/echo-torrent/{folders.json,resolv.conf,system-revision} \
    /etc/echo-torrent/installed/* /etc/NetworkManager/dispatcher.d/90-echo-torrent-engine \
    /etc/polkit-1/rules.d/49-echo-torrent-engine.rules
}
leftovers() {
  ls -d /etc/echo-torrent/before.* "$H/.config/echo-torrent/engine"/trial.* /run/systemd/system/echo-torrent-engine.service.d 2>/dev/null
}

echo "2. this build installed over it, with no source folder to be found"
check "cmake --install" N cmake --install "$REPO/build" --prefix "$H/.local" >"$T/cmake-install.log"
new_engine="$(sha256sum "$REPO/build/engine/echo-torrent-engine" | cut -c1-64)"
new_app="$(sha256sum "$APP" | cut -c1-64)"
for hidden in "$their_home/Projects" "$REPO"; do
  [[ ! -d $hidden ]] || mount -t tmpfs -o mode=000 tmpfs "$hidden"
done
check "the sources are out of reach" test ! -e "$REPO/bin/install-system"
check "the app is this build's" test "$new_app" != "$(sha256sum "$T/old/bin/echo-torrent" | cut -c1-64)"
# A release that changes the system files, so that there is something to decline
# or put back whether or not this one does.
template=$H/.local/lib/echo-torrent/system/share/system/echo-torrent-engine.service.in
echo "# a newer release" >>"$template"
names() { N timeout 60 "$APP" status --json | jq -r '.torrents[].name' | sort | tr '\n' ' '; }
check "the new app lists the test engine's torrents" test "$(names)" = "half.bin kept-paused.bin later seeding.bin waiting.bin " -o \
  "$(names)" = "half.bin kept-paused.bin seeding.bin waiting.bin "
systemctl stop echo-torrent-engine.service
check "and has no other engine to turn to" test "$(N timeout 60 "$APP" status --json | jq -r .engine)" != ready
systemctl start echo-torrent-engine.service
until_true 40 rpc session_get
N timeout 240 "$APP" update --check --json >"$T/check.json" 2>&1
check "it says the system files are old" grep -q '"systemFiles":"old"' "$T/check.json"
root_files >"$T/root.old"
# finish ANSWER: "update --finish", its answer typed.
finish() { echo "$1" | N timeout 200 "$APP" update --finish >"$T/finish.log" 2>&1; }

echo "3. declined"
old_pid=$(pid)
finish n
code=$?
check "cancelled ($code)" test $code = 130
check "nothing root owns changed" diff "$T/root.old" <(root_files)
check "the engine wasn't restarted" test "$(pid)" = "$old_pid"
check "torrents, paused states and settings as before" unchanged

echo "4. failing, with the engine running"
cp "$template" "$T/template"
sed -i '0,/^ExecStartPre=/s//ExecStartPre=\/usr\/bin\/false\n&/' "$template"
finish y
code=$?
tail -n 3 "$T/finish.log"
check "it failed ($code)" test $code != 0 -a $code != 130
check "and says the old files are back" grep -q "old files are back" "$T/finish.log"
check "every file is as it was" diff "$T/root.old" <(root_files)
check "the engine runs" active
check "nothing is left behind" test -z "$(leftovers)"
check "torrents, paused states and settings as before" unchanged

echo "5. accepted"
cp "$T/template" "$template"
old_pid=$(pid)
finish y
code=$?
check "finished ($code)" test $code = 0
check "the new unit is installed" grep -q "a newer release" /etc/systemd/system/echo-torrent-engine.service
check "a new revision is recorded" test "$(grep system-revision <(root_files))" != "$(grep system-revision "$T/root.old")"
check "the engine answers" until_true 40 rpc session_get
check "as a new process" test "$(pid)" != "$old_pid"
runs_new() {
  local p
  p=$(pgrep -f "^$H/.local/lib/echo-torrent/echo-torrent-engine " | head -1)
  [[ -n $p && $(sha256sum "/proc/$p/exe" | cut -c1-64) == "$new_engine" ]]
}
check "running this build's engine" runs_new
check "nothing is left behind" test -z "$(leftovers)"
check "torrents, paused states and settings as before" unchanged

echo "6. the engine stopped before the update"
systemctl stop echo-torrent-engine.service
sums() { find "$H/.config/echo-torrent/engine/resume" "$H/.config/echo-torrent/engine/torrents" -type f -print0 | sort -z | xargs -0 sha256sum; }
sums >"$T/sums"
root_files >"$T/root.old"
echo "# newer still" >>"$template"
cp "$template" "$T/template"
sed -i '0,/^ExecStartPre=/s//ExecStartPre=\/usr\/bin\/false\n&/' "$template"
# A unit that fails before and after says nothing, so only the new one is broken.
finish y
code=$?
check "failing ($code): the old files are back" diff "$T/root.old" <(root_files)
check "and the engine is left stopped" test "$code" != 0 -a "$("$T/systemctl.real" show -p ActiveState --value "$UNIT")" != active
cp "$T/template" "$template"
: >"$T/systemctl.log"
finish y
code=$?
check "accepted ($code)" test $code = 0
check "tried on a folder of its own, twice" test "$(grep '^launched' "$T/systemctl.log" | grep -c '/engine/trial\.')" = 2 -a \
  "$(grep -c '^launched' "$T/systemctl.log")" = 2
check "the engine is left stopped" test "$("$T/systemctl.real" show -p ActiveState --value "$UNIT")" != active
check "no torrent's files were written" diff "$T/sums" <(sums)
check "nothing is left behind" test -z "$(leftovers)"
systemctl start echo-torrent-engine.service
check "started again, everything is as before" unchanged

systemctl stop echo-torrent-engine.service
isolated || { echo "  FAIL the isolation didn't hold"; failures=$((failures + 1)); }
ip netns pids "$NS" | xargs -r kill 2>/dev/null
if ((failures)); then tail -n 20 "$T/finish.log"; fi
echo "failures: $failures"
exit $((failures > 0))
