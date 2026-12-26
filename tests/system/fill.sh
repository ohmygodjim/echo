#!/bin/bash
# The fill, for real, on an exFAT image: the window adds, its helper fills, the
# helper is killed halfway, the drive runs full, a half downloaded file is
# filled, and a magnet goes through staging. Run bin/build first. Uses sudo.
set -uo pipefail
. "$(dirname "$0")/netns.sh"
. "$(dirname "$0")/drive.sh"
trap tear_down EXIT

set_up
make_source big.bin $SIZE
make_source half.bin $((SIZE + 5000000))
make_source link.bin $((SIZE + 9000000))
start_daemon || { echo "no daemon"; exit 1; }
same() { cmp -s "$SRC/$1" "$DL/$1"; }
BIG=$(hash_of big.bin)
PART="$DL/big.bin.part"

# The whole fill can take a second, less than it takes to notice it is halfway.
# So the helper is held, and only let run a slice at a time.
step_to() {
  local end=$((SECONDS + 60))
  until part_over "$PART" "$1"; do
    ((SECONDS < end)) || return 1
    kill -CONT "$(helper_pid)"; sleep 0.01; kill -STOP "$(helper_pid)"
  done
}

echo "1. A .torrent: filled with the window closed, the helper killed halfway"
rm -f "$W/stop"
in_ns "$W/latency.pid" python3 -I "$PEER" latency "$SOCK" "$W/stop" >"$W/latency.log" &
latency=$!
open_window "$SRC/big.bin.torrent"
check "the helper starts writing" until_true 30 part_over "$PART" 50000000
kill -STOP "$(helper_pid)"
row "$BIG" state >"$W/state"; row "$BIG" prepareTotal >"$W/total"; row "$BIG" preparedBytes >"$W/done"
echo "     status: $(cat "$W/state") $(cat "$W/done")/$(cat "$W/total")"
check "status says preparing, and how far" grep -q preparing "$W/state"
close_window
check "it goes on without the window" step_to $((SIZE / 2))
kill -KILL "$(helper_pid)"
sleep 1
half=$(size_of "$PART")
check "killed partway: $half of $SIZE" test "$half" -lt "$SIZE"
check "still paused" is "$BIG" status 0
in_ns "$W/again.pid" "$APP" prepare >>"$W/helper.log" 2>&1 &
again=$!
check "a new helper finishes it" until_true 90 is "$BIG" status 4
check "exactly its size" test "$(size_of "$PART")" = "$SIZE"
touch "$W/stop"; wait "$latency"
echo "     $(cat "$W/latency.log")"
check "RPC never stalled (worst under 1 s)" awk -F'worst=' '{exit !($2+0 < 1)}' "$W/latency.log"
seed big.bin
check "downloads to the end" until_true 180 is "$BIG" percent_done 1.0
check "and the content is right" same big.bin
stop_seeders
kill "$(helper_pid)"; wait "$again" 2>/dev/null
rpc torrent_remove "{\"ids\":[\"$BIG\"],\"delete_local_data\":true}" >/dev/null

echo "2. Full drive halfway, then room again; pause and resume while filling"
open_window "$SRC/big.bin.torrent"
check "writing" until_true 30 part_over "$PART" 50000000
# The helper is held still meanwhile: a fast fill takes more than the 4 MB left
# over between the two commands, and then there would be no ballast at all.
kill -STOP "$(helper_pid)"
free=$(df --output=avail -B1 "$MNT" | tail -1)
check "the drive is filled up around it" fallocate -l $((free - 4000000)) "$MNT/ballast"
kill -CONT "$(helper_pid)"
is_error() { [[ $(row "$BIG" state) == error ]]; }
check "the torrent shows the error" until_true 30 is_error
echo "     $(row "$BIG" error), at $(size_of "$PART")"
check "never started" is "$BIG" status 0
rm "$MNT/ballast"
cli resume "$BIG" >/dev/null
check "writing again" until_true 30 part_over "$PART" $((SIZE / 3))
cli pause "$BIG" >/dev/null
sleep 1; a=$(size_of "$PART"); sleep 2; b=$(size_of "$PART")
check "paused: not growing ($a, $b)" test "$a" = "$b"
cli resume "$BIG" >/dev/null
check "resumed to the end" until_true 90 is "$BIG" status 4
check "exactly its size" test "$(size_of "$PART")" = "$SIZE"
seed big.bin
check "downloads to the end" until_true 180 is "$BIG" percent_done 1.0
check "and the content is right" same big.bin
stop_seeders
close_window
rpc torrent_remove "{\"ids\":[\"$BIG\"],\"delete_local_data\":true}" >/dev/null

echo "3. A half downloaded file: what is there is not touched"
HALF=$(hash_of half.bin)
# With its usual preallocation the daemon gives a file on exFAT its full length
# at once. Without, what it has written is all there is, as with a file whose
# filling was cut short.
preallocation() {
  stop_daemon
  python3 -I -c 'import json,sys
p=sys.argv[1]; s=json.load(open(p)); s["preallocation"]=int(sys.argv[2]); json.dump(s,open(p,"w"))' \
    "$CONFIG/engine/settings.json" "$1"
  start_daemon
}
preallocation 0
PART="$DL/half.bin.part"
rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$SRC/half.bin.torrent")\"}" >/dev/null
# Offered only the first 300 pieces, so the file stops short of its size.
seed half.bin 0 300
check "part of it arrives" until_true 60 is "$HALF" have_valid $((300 << 20))
rpc torrent_stop "{\"ids\":[\"$HALF\"]}" >/dev/null
stop_seeders
sleep 3
had=$(size_of "$PART")
check "it is only partly there ($had)" test "$had" = $((300 << 20))
before=$(head -c "$had" "$PART" | sha256sum)
open_window
check "window answering" until_true 20 test "$(row "$HALF" state)" != ""
cli resume "$HALF" >/dev/null
check "filled and started" until_true 90 is "$HALF" status 4
check "to its full size" test "$(size_of "$PART")" = $((SIZE + 5000000))
check "the bytes that were there are unchanged" test "$(head -c "$had" "$PART" | sha256sum)" = "$before"
seed half.bin
check "downloads to the end" until_true 180 is "$HALF" percent_done 1.0
check "and the content is right" same half.bin
stop_seeders
close_window
rpc torrent_remove "{\"ids\":[\"$HALF\"],\"delete_local_data\":true}" >/dev/null

preallocation 1

echo "4. A magnet: metadata in staging, then filled where it belongs"
LINK=$(hash_of link.bin)
PART="$DL/link.bin.part"
open_window "magnet:?xt=urn:btih:$LINK&dn=link.bin"
check "added into staging" until_true 30 test "$(t "$LINK" download_dir)" != gone
check "nothing on the drive yet" test ! -e "$PART"
seed link.bin 200000000
check "moved to the drive and filled" until_true 120 part_over "$PART" $((SIZE + 9000000 - 1))
check "nothing left in staging" test -z "$(ls -A "$CONFIG/staging" 2>/dev/null)"
check "downloads to the end" until_true 180 is "$LINK" percent_done 1.0
check "and the content is right" same link.bin
check "in the download folder" is "$LINK" download_dir "\"$DL\""

echo "failures: $failures"
exit $((failures > 0))
