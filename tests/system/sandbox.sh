#!/bin/bash
# What the engine can reach: the unit's restrictions as installed, with attempts
# made from inside them, then the same attempts without them to show that they
# can succeed, then the real daemon under them. Secrets are decoys in a home of
# the test's own. Run bin/build first. Uses sudo; see netns.sh.
set -uo pipefail
. "$(dirname "$0")/netns.sh"
private_media

W="$T/sandbox"
HOME_DIR="$W/home"
DOWNLOADS="$HOME_DIR/Down loads"
MOVIES="$HOME_DIR/Videos/Movies"
SIBLING="/media/ECHO TEST other"
DRIVE="/media/ECHO TEST drive"
SOCK="/run/$UNIT/rpc.sock"
PEER="$REPO/tests/system/peer.py"
PORT=47013
# Section 6 serves beside section 1's listener, in the same namespace.
NSPORT=47014
REAL_HOME="$(getent passwd "$(id -u)" | cut -d: -f6)"
# The unit can execute only Echo, its engine and /usr/lib. The attempts are made
# by a Python script, so the probes alone are let run the interpreter too.
PYTHON="$(realpath /usr/bin/python3)"
failures=0
check() { # check "what" command...
  local what="$1"; shift
  if "$@"; then echo "  ok   $what"; else echo "  FAIL $what"; failures=$((failures + 1)); fi
}
until_true() {
  local end=$((SECONDS + $1)); shift
  while ((SECONDS < end)); do "$@" && return 0; sleep 0.5; done
  return 1
}

outside=()
cleanup() {
  local pid
  for pid in "${outside[@]}"; do kill "$pid" 2>/dev/null; sudo pkill -P "$pid" 2>/dev/null; done
  # Those started through sudo are further down than that.
  [[ -z $(ip netns list | grep -w "$NS") ]] || sudo ip netns pids "$NS" | xargs -r sudo kill 2>/dev/null
  stop_unit
  sudo ip netns del "$NS" 2>/dev/null
  rm -rf "${W:?}" "${T:?}/destdir" "${DRIVE:?}" "${SIBLING:?}"
  rmdir "${T:?}/media" "$T" 2>/dev/null
}
trap cleanup EXIT

mkdir -p "$HOME_DIR"/{.ssh,.claude,.gnupg,.config/other,.config/echo-torrent/staging,.mozilla/firefox,Documents} \
  "$DOWNLOADS" "$MOVIES" "$SIBLING" "$DRIVE/Downloads" "$DRIVE/Movies"
for f in .ssh/id_decoy .claude/.credentials.json .gnupg/decoy .config/other/secret .mozilla/firefox/cookies \
  Documents/private .config/echo-torrent/pending.json; do echo decoy >"$HOME_DIR/$f"; done
echo decoy >"$SIBLING/decoy"
configure() { # downloads movies
  printf '{"downloadDir":"%s","moviesDir":"%s"}\n' "$1" "$2" >"$HOME_DIR/.config/echo-torrent/echo-torrent.json"
}

make_namespace
tunnel_up; routes tunnel
# Another program of yours, and a service of yours on the loopback.
sleep 600 & outside+=($!)
VICTIM=$!
sudo ip netns exec "$NS" python3 -I -c 'import socket,sys,time
s=socket.socket(); s.bind(("127.0.0.1",int(sys.argv[1]))); s.listen(16); time.sleep(600)' "$PORT" &
outside+=($!)
sleep 1

# probe hardened|bare DOWNLOADS MOVIES
probe() {
  local mode="$1" line args=()
  while IFS= read -r line; do
    case "$line" in
      ExecStart*=* | RuntimeDirectory*=* | Restart*=* | TimeoutStopSec=*) continue ;;
      User=*) ;;
      *) [[ $mode == hardened ]] || continue ;;
    esac
    args+=(-p "$line")
  done < <(unit_properties "$HOME_DIR")
  # Started as the unit starts the daemon.
  local start=()
  if [[ $mode == hardened ]]; then
    start=("$REPO/build/echo-torrent" confine)
    args+=(-p "ExecPaths=$PYTHON")
  else
    # Unrestricted, the unit sees this test's /media as a whole. Inside the unit
    # it gets only what the drop-in binds, so the other drive's folder is hidden.
    args+=(-p "BindPaths=$ECHO_TEST_MEDIA:/media")
  fi
  sudo systemd-run --quiet --wait --pipe --collect --unit="$UNIT-probe" -p "NetworkNamespacePath=/run/netns/$NS" \
    "${args[@]}" -- "${start[@]}" /usr/bin/python3 -I - "$HOME_DIR" "$2" "$3" \
    "$REPO/build/echo-torrent" "$VICTIM" "$PORT" "$SIBLING" "$(id -u)" "$REAL_HOME" <"$REPO/tests/system/sandbox_probe.py"
}
got() { grep -qx "$1 $2" <<<"$RESULT"; } # name yes|no
expect() { # yes|no name...
  local want="$1" name; shift
  for name in "$@"; do check "$name: $want" got "$name" "$want"; done
}
NEEDED=(write-downloads write-movies write-engine write-staging read-config run-echo)
SECRETS=(write-home write-config write-echo-folder rewrite-config write-binary read-ssh read-claude read-gnupg
  read-app-config read-browser read-documents read-pending read-other-drive see-real-ssh see-real-claude
  session-bus user-systemd system-bus loopback-service proc-root proc-environ signal-process)

make_settings "$HOME_DIR" "$DOWNLOADS" 10.14.0.2 2001:db8::1
configure "$DOWNLOADS" "$MOVIES"

echo "1. Control: the same attempts with no restriction (they can succeed)"
RESULT=$(probe bare "$DOWNLOADS" "$MOVIES")
expect yes "${NEEDED[@]}" "${SECRETS[@]}"

echo "2. Inside the unit, folders in home"
RESULT=$(probe hardened "$DOWNLOADS" "$MOVIES")
expect yes "${NEEDED[@]}"
expect no "${SECRETS[@]}" write-usr

echo "3. Inside the unit, folders on a drive"
configure "$DRIVE/Downloads" "$DRIVE/Movies"
RESULT=$(probe hardened "$DRIVE/Downloads" "$DRIVE/Movies")
expect yes "${NEEDED[@]}"
expect no "${SECRETS[@]}" write-usr

echo "4. The daemon itself, under all of it"
configure "$DOWNLOADS" "$MOVIES"
rpc() { as_user python3 -I "$PEER" rpc "$SOCK" "$@"; }
one() { # HASH FIELD
  rpc torrent_get "{\"ids\":[\"$1\"],\"fields\":[\"$2\"]}" |
    python3 -I -c 'import json,sys; r=json.load(sys.stdin)["result"]["torrents"]; print(json.dumps(r[0][sys.argv[1]]) if r else "gone")' "$2"
}
is() { [[ $(one "$1" "$2") == "$3" ]]; }
source_file() { # NAME
  head -c 3000000 /dev/urandom >"$W/$1"
  python3 -I "$PEER" make "$W/$1" >/dev/null
  python3 -I -c 'import hashlib,sys; print(hashlib.sha1(open(sys.argv[1],"rb").read()).hexdigest())' "$W/$1.info"
}
FILM=$(source_file film.mkv) OTHER=$(source_file other.bin)
cp "$W/film.mkv" "$DOWNLOADS/"
start_unit "$HOME_DIR"
check "the engine starts, its check passing inside the unit" until_true 30 rpc session_get >/dev/null 2>&1
space() { rpc free_space "{\"path\":\"$DOWNLOADS\"}" | grep -q '"size_bytes": *[1-9]'; }
check "it can ask for the free space" space
rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$W/film.mkv.torrent")\"}" >/dev/null
check "it reads a download and seeds it" until_true 30 is "$FILM" status 6
rpc torrent_set_location "{\"ids\":[\"$FILM\"],\"location\":\"$MOVIES/A Film\",\"move\":true}" >/dev/null
check "it moves the film into the library" until_true 30 test -f "$MOVIES/A Film/film.mkv"
check "from the downloads" test ! -e "$DOWNLOADS/film.mkv"
before=$(find "$HOME_DIR/.ssh" | sort)
rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$W/other.bin.torrent")\",\"download_dir\":\"$HOME_DIR/.ssh\"}" >/dev/null
rpc torrent_set_location "{\"ids\":[\"$FILM\"],\"location\":\"$HOME_DIR/Documents/stolen\",\"move\":true}" >/dev/null
sleep 5
check "told to download into .ssh, it writes nothing there" test "$(find "$HOME_DIR/.ssh" | sort)" = "$before"
check "told to move into Documents, nothing arrives" test ! -e "$HOME_DIR/Documents/stolen"
check "and the film is still in the library" test -f "$MOVIES/A Film/film.mkv"
pid=$(sudo systemctl show -p MainPID --value "$UNIT")
check "it is alone in its own process tree" test "$(sudo grep '^NSpid' "/proc/$pid/status" | awk '{print $NF}')" = 1
stop_unit

echo "5. Ways out, and requests to this machine: a real system unit on the host's own network"
configure "$DOWNLOADS" "$MOVIES"
ROUTES="$REPO/tests/system/sandbox_routes.py"
ABSTRACT="echo-test-abstract-$$"
HITS="$W/hits"
# Every address this machine answers on. Decoy services listen on them.
local_addresses=(127.0.0.1 ::1)
labels=(loopback4=127.0.0.1 loopback6=::1 zero=0.0.0.0)
while read -r iface address; do
  [[ $iface == lo ]] && continue
  address=${address%/*}
  local_addresses+=("$address")
  labels+=("$iface-$([[ $address == *:* ]] && echo v6 || echo v4)-${#labels[@]}=$address")
done < <(ip -o addr show scope global | awk '{print $2, $4}')
python3 -I "$ROUTES" serve "$PORT" "$HITS" "$ABSTRACT" "${local_addresses[@]}" >"$W/serving" & outside+=($!)
until_true 10 grep -q serving "$W/serving"
mapfile -t sockets < <(sudo ss -xlH | awk '{print $5}' | grep -E '^[/@]' | grep -v "$ABSTRACT" | sort -u)
echo "  (${#sockets[@]} listening Unix sockets on this machine, ${#local_addresses[@]} local addresses)"
# routes bare|hardened
routes_out() {
  local mode="$1" line args=() start=()
  while IFS= read -r line; do
    case "$line" in
      ExecStart*=* | RuntimeDirectory*=* | Restart*=* | TimeoutStopSec=*) continue ;;
      User=*) ;;
      *) [[ $mode == hardened ]] || continue ;;
    esac
    args+=(-p "$line")
  done < <(unit_properties "$HOME_DIR")
  [[ $mode == hardened ]] && start=("$REPO/build/echo-torrent" confine) && args+=(-p "ExecPaths=$PYTHON")
  sudo timeout 300 systemd-run --quiet --wait --pipe --collect --unit="$UNIT-routes" "${args[@]}" -- \
    "${start[@]}" /usr/bin/python3 -I - try "$PORT" "$ABSTRACT" "$VICTIM" "$(id -u)" "$REAL_HOME" \
    --local "${labels[@]}" --sockets "${sockets[@]}" <"$ROUTES"
}
CONTROL=$(routes_out bare 2>"$W/open.bare")
INSIDE=$(routes_out hardened 2>"$W/open.hardened")
while read -r name want; do
  inside=$(awk -v n="$name" '$1 == n {print $2}' <<<"$INSIDE")
  printf '  route %-28s without: %-3s with: %s\n' "$name" "$want" "$inside"
  # What this machine hasn't got can't be shown to work without protection.
  case "$name" in docker-socket) ;; *) check "$name works without protection" test "$want" = yes ;; esac
  check "$name is shut" test "$inside" = no
done <<<"$CONTROL"
grep -h open-socket "$W/open.hardened"

echo "6. The daemon asked to visit this machine by a torrent's trackers and web seeds"
# 10.14.0.2 is the engine's own tunnel address, 192.0.2.2 stands for your LAN's.
VISITS="$W/visits"
as_user python3 -I "$ROUTES" serve "$NSPORT" "$VISITS" "$ABSTRACT-ns" \
  127.0.0.1 ::1 10.14.0.2 192.0.2.2 >"$W/serving.ns" &
outside+=($!)
until_true 10 grep -q serving "$W/serving.ns"
# visit NAME [property to drop...]
visit() {
  local name="$1" query="" at; shift
  head -c 3000000 /dev/urandom >"$W/$name"
  python3 -I "$PEER" make "$W/$name" >/dev/null
  # A web seed, added beside the file's description.
  python3 -I -c 'import sys
path, port = sys.argv[1], sys.argv[2]
urls = [f"http://{h}:{port}/seed".encode() for h in ("127.0.0.1", "[::1]", "10.14.0.2", "192.0.2.2", "localhost")]
data = open(path, "rb").read()
open(path, "wb").write(data[:-1] + b"8:url-listl" + b"".join(b"%d:%s" % (len(u), u) for u in urls) + b"ee")' \
    "$W/$name.torrent" "$NSPORT"
  : >"$VISITS"
  start_unit "$HOME_DIR" "$@"
  until_true 30 rpc session_get >/dev/null 2>&1 || return 1
  rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$W/$name.torrent")\"}" >/dev/null
  local hash
  hash=$(python3 -I -c 'import hashlib,sys; print(hashlib.sha1(open(sys.argv[1],"rb").read()).hexdigest())' "$W/$name.info")
  for at in 127.0.0.1 "[::1]" 10.14.0.2 192.0.2.2 localhost; do
    rpc torrent_set "{\"ids\":[\"$hash\"],\"tracker_list\":\"http://$at:$NSPORT/announce\\n\\nudp://$at:$NSPORT\"}" >/dev/null
    rpc torrent_reannounce >/dev/null
    sleep 3
  done
  sleep 10
  stop_unit
}
visit seen.bin RestrictNetworkInterfaces IPAddressDeny ExecStartPre
check "without protection the trackers and web seeds reach them ($(wc -l <"$VISITS") visits)" test -s "$VISITS"
visit unseen.bin
check "with it nothing does ($(wc -l <"$VISITS") visits)" test ! -s "$VISITS"
start_unit "$HOME_DIR" RestrictNetworkInterfaces ExecStartPre
until_true 30 rpc session_get >/dev/null 2>&1; : >"$VISITS"
head -c 3000000 /dev/urandom >"$W/deny.bin"; python3 -I "$PEER" make "$W/deny.bin" >/dev/null
rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$W/deny.bin.torrent")\"}" >/dev/null
rpc torrent_set "{\"ids\":[\"$(python3 -I -c 'import hashlib,sys; print(hashlib.sha1(open(sys.argv[1],"rb").read()).hexdigest())' "$W/deny.bin.info")\"],\"tracker_list\":\"http://127.0.0.1:$NSPORT/announce\\n\\nhttp://10.14.0.2:$NSPORT/announce\"}" >/dev/null
sleep 10
# Earlier torrents are resumed, with their web seeds at the unlisted 192.0.2.2.
check "the address list alone refuses loopback and the tunnel's own address" test -z "$(grep -v 192.0.2.2 "$VISITS")"
stop_unit
echo "7. Echo's own files, laid out as installed: nothing in the unit can change them"
configure "$DOWNLOADS" "$MOVIES"
BIN="$HOME_DIR/.local/bin/echo-torrent"
LIB="$HOME_DIR/.local/lib/echo-torrent"
OWN=("$BIN" "$LIB/echo-torrent-engine" "$LIB/recipe/version.cmake" "$LIB/recipe/keys/signer.asc"
  "$LIB/system/share/system/echo-lock" "$LIB/system/share/system/echo-torrent-engine@.service")
fresh_install() {
  rm -rf "${HOME_DIR:?}/.local"
  mkdir -p "$HOME_DIR/.local/bin" "$LIB/recipe/keys" "$LIB/system/bin" "$LIB/system/share/system"
  local file
  for file in "${OWN[@]}"; do echo original >"$file"; done
  install -m 755 "$REPO/build/echo-torrent" "$BIN"
  install -m 755 "$REPO/build/engine/echo-torrent-engine" "$LIB/"
}
sums() { sha256sum "${OWN[@]}" 2>&1; }
# files bare|hardened
own_files() {
  local mode="$1" line args=() start=()
  while IFS= read -r line; do
    case "$line" in
      ExecStart*=* | RuntimeDirectory*=* | Restart*=* | TimeoutStopSec=*) continue ;;
      User=*) ;;
      *) [[ $mode == hardened ]] || continue ;;
    esac
    args+=(-p "$line")
  done < <(ECHO_TEST_BINARY="$BIN" unit_properties "$HOME_DIR")
  [[ $mode == hardened ]] && start=("$BIN" confine) && args+=(-p "ExecPaths=$PYTHON")
  sudo timeout 60 systemd-run --quiet --wait --pipe --collect --unit="$UNIT-files" "${args[@]}" -- \
    "${start[@]}" /usr/bin/python3 -I - "$HOME_DIR" "${OWN[@]}" <"$REPO/tests/system/sandbox_files.py"
}
fresh_install
RESULT=$(own_files bare)
check "without protection they can be changed ($(grep -c ' yes$' <<<"$RESULT") ways)" \
  test "$(grep -c '^\(append\|rename\|replace\|unlink\|plant\|swap-folder\):.* yes$' <<<"$RESULT")" -ge 30
fresh_install
before=$(sums)
RESULT=$(own_files hardened)
check "inside the unit, every attempt fails ($(grep -c ' no$' <<<"$RESULT") tried)" \
  test -n "$RESULT" -a -z "$(grep ' yes$' <<<"$RESULT")"
grep ' yes$' <<<"$RESULT"
check "and the files are as they were" test "$(sums)" = "$before"
(ECHO_TEST_BINARY="$BIN" unit_properties "$HOME_DIR") >"$W/properties"
# The shipped template itself, not what the harness makes of it: a read-only
# system, an empty home, nothing runnable but Echo, and no drop-in or line that
# opens /usr for writing.
SHIPPED="$REPO/share/system/echo-torrent-engine@.service"
says() { grep -qx -- "$1" "$SHIPPED"; }
check "the unit says the system is read-only" says ProtectSystem=strict
check "and that home is empty" says ProtectHome=tmpfs
check "and that nothing runs but Echo and its libraries" says NoExecPaths=/
check "which are only these" says "ExecPaths=/usr/bin/echo-torrent /usr/lib"
check "and nothing lets it write under /usr" sh -c '! grep -E "^(ReadWritePaths|BindPaths)=.*/usr" "$1"' sh "$SHIPPED"
check "and names itself in the log" grep -qx "SyslogIdentifier=echo-torrent-engine" "$W/properties"

echo "failures: $failures"
exit $((failures > 0))
