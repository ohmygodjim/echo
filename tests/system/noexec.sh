#!/bin/bash
# The shipped unit's NoExecPaths, on Echo as installed and set up (realrig.sh: a
# throwaway VM only): the engine starts under it, its probe answers and Echo
# reports protected, and a script named to the engine over its RPC socket
# (script_torrent_added) runs from none of the places it can be written to. Each
# place gets a shell script, and a compiled program too: the script is refused
# for its shell whatever the place, the program only if the place itself is
# noexec. Both do run with NoExecPaths cleared, so a run would be seen. Run
# bin/build first, then
#   sudo env ECHO_TEST_VM=1 tests/system/noexec.sh
set -uo pipefail
. "$(dirname "$0")/realrig.sh"
ECHO_TEST_MNT="/media/ECHO TEST noexec"
. "$(dirname "$0")/rigdrive.sh"

IMG="$T/noexec.img"
DL="$THOME/Downloads" # the downloads at home, the films on the drive
cleanup() { tear_down; }
set_up

rpc() { as_user python3 -I "$PEER" rpc "$SOCK" "$@"; }
answers() { until_true 60 rpc session_get >/dev/null 2>&1; }
status() { as_user "$APP" status --json 2>/dev/null; }
protected() {
  local said
  said="$(status)" || return 1
  [[ $(jq -r '.engine + " " + .vpn.lockState + " " + (.vpn.blocked | tostring)' <<<"$said") == "ready on false" ]]
}

start_unit
check "the engine starts" answers
pid=$(engine_pid)
check "as the shipped unit, with no drop-in of the test's" test ! -e "$dropins/90-test.conf"
says=$(systemctl show -p NoExecPaths --value "$UNIT")
check "it carries NoExecPaths ($says)" grep -qE '(^| )/( |$)' <<<"$says"
echo "  ExecPaths: $(systemctl show -p ExecPaths --value "$UNIT")"
probe="/run/echo-torrent-engine/$TUSER/probe.sock"
check "probe.sock is there" test -S "$probe"
report() {
  as_user python3 -I -c 'import socket,sys
s=socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1])
got=s.recv(4096); print(got.decode("utf-8","replace").strip()); sys.exit(0 if got else 1)' "$probe"
}
said=$(report); answered=$?
check "probe.sock answers ($said)" test "$answered" = 0
check "Echo reports protected" until_true 90 protected
echo "  status: $(status | jq -c '{engine, vpn: (.vpn | {connected, locked, exposed, blocked, lockState})}')"

# The four places: name, and folder as the engine sees it.
places=("downloads=$DL" "media=$MNT/Movies" "tmp=/tmp" "shm=/dev/shm")
noexec_there() { # path, in the engine's view
  python3 -I -c 'import os,sys; sys.exit(0 if os.statvfs(sys.argv[1]).f_flag & os.ST_NOEXEC else 1)' \
    "/proc/$(engine_pid)/root$1"
}
# A program for each place that only says it ran.
for place in "${places[@]}"; do
  name=${place%%=*}
  printf '#include <fcntl.h>\nint main(void) { return open("%s/ran-%s-program", O_CREAT | O_WRONLY, 0644) < 0; }\n' \
    "$DL" "$name" | cc -x c -o "$T/echo-probe-$name.bin" - || exit 1
done
# Puts one there, as anyone who can write there could.
plant() { # name folder kind
  local path="$2/echo-probe-$1.$3" seen
  # The drive and home are the same files inside and out; /tmp and /dev/shm are
  # the engine's own.
  seen="$path"
  [[ $1 != tmp && $1 != shm ]] || seen="/proc/$(engine_pid)/root$path"
  if [[ $3 == sh ]]; then
    printf '#!/bin/sh\n: >"%s/ran-%s-sh"\n' "$DL" "$1" >"$seen"
  else
    cp "$T/echo-probe-$1.bin" "$seen"
  fi
  [[ $1 == media ]] || chown "$TUSER:" "$seen"
  chmod 755 "$seen"
}
name_script() { # path: what a program on the engine's socket can ask
  rpc session_set "{\"script_torrent_added_enabled\":true,\"script_torrent_added_filename\":\"$1\"}" >/dev/null
  rpc session_get '{"fields":["script_torrent_added_enabled","script_torrent_added_filename"]}' |
    jq -e --arg path "$1" '.result.script_torrent_added_enabled and .result.script_torrent_added_filename == $path' >/dev/null
}
# A torrent with its metadata: the engine runs the script once it has that.
add_torrent() {
  local file="$SRC/noexec-$RANDOM$RANDOM.bin"
  head -c 100000 /dev/urandom >"$file"
  python3 -I "$PEER" make "$file" >/dev/null
  rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$file.torrent")\"}" | grep -q torrent_added
}
attempt() { # name folder kind
  local path="$2/echo-probe-$1.$3"
  plant "$1" "$2" "$3"
  check "$1 $3: it is in the engine's view" test -f "/proc/$(engine_pid)/root$path"
  rm -f "$DL/ran-$1-$3" "$DL/ran-$1-program"
  check "$1 $3: the engine takes it as its script" name_script "$path"
  since="$(date '+%Y-%m-%d %H:%M:%S')"
  check "$1 $3: a torrent is added" add_torrent
  sleep 5
}
denied() { # path
  journalctl --no-pager -o cat -u "$UNIT" --since "$since" | grep -F "$1" | grep -i "permission denied"
}

echo "1. Refused, under the shipped unit"
grep -E " (/tmp|/dev/shm) " "/proc/$(engine_pid)/mountinfo" | awk '{print "  in the engine: " $5 " " $6}'
for place in "${places[@]}"; do
  name=${place%%=*} folder=${place#*=}
  check "$name: mounted noexec for the engine" noexec_there "$folder"
  for kind in sh bin; do
    attempt "$name" "$folder" "$kind"
    ran="$DL/ran-$name-sh"
    [[ $kind == sh ]] || ran="$DL/ran-$name-program"
    check "$name $kind: it did not run" test ! -e "$ran"
    line=$(denied "$folder/echo-probe-$name.$kind" | head -1)
    check "$name $kind: the engine logs the refusal (${line##*echo-torrent-engine: })" test -n "$line"
  done
done

echo "2. Control: the same with NoExecPaths cleared (a run would be seen)"
rm -f "$DL"/ran-*
stop_unit
test_dropin 'NoExecPaths=' 'ExecPaths='
start_unit
check "engine answers" answers
for place in "${places[@]}"; do
  name=${place%%=*} folder=${place#*=}
  for kind in sh bin; do
    attempt "$name" "$folder" "$kind"
    ran="$DL/ran-$name-sh"
    [[ $kind == sh ]] || ran="$DL/ran-$name-program"
    check "$name $kind: without the restriction it runs" test -e "$ran"
  done
done
stop_unit
test_dropin
rm -f "$DL"/ran-* "$DL"/echo-probe-* "$MNT"/Movies/echo-probe-*

echo "failures: $failures"
exit $((failures > 0))
