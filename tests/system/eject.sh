#!/bin/bash
# Eject and return, over and over, under the engine's unit as shipped: a
# download from a web seed (whose late answers make the engine keep a stopped
# torrent's file open), a seeding one and a paused one, on an exFAT drive. Each
# time the drive must really be let go, and exactly what ran must come back.
# udisks is stood in for by umount. Run bin/build first. Uses sudo.
set -uo pipefail
. "$(dirname "$0")/netns.sh"
private_media
ECHO_TEST_MNT="/media/ECHO TEST eject"
. "$(dirname "$0")/drive.sh"
SOCK="/run/$UNIT/rpc.sock"

IMG="$T/eject.img"
ROUNDS=22

remove_all() {
  stop_unit
  [[ -z ${web:-} ]] || sudo pkill -f "peer.py web $SRC " 2>/dev/null
  [[ -z ${busy:-} ]] || kill "$busy" 2>/dev/null
  tear_down
  sudo ip netns del "$NS-peer" 2>/dev/null
  rm -rf "${T:?}/destdir"
  rmdir "$MNT" "${T:?}/media" "$T" 2>/dev/null
}
trap remove_all EXIT

set_up
tunnel_down; tunnel_with_peer
make_settings "$HOME_DIR" "$DL" 10.14.0.2 2001:db8::1 '"dht-enabled":false,"utp-enabled":false,"download-queue-enabled":false'
make_source web.bin $((700 * 1000 * 1000))
python3 -I "$PEER" make "$SRC/web.bin" --webseed http://$PEER_ADDR:8000/web.bin >/dev/null
make_source seeding.bin 4000000
make_source paused.bin 3000000
WEB=$(hash_of web.bin) SEEDING=$(hash_of seeding.bin) PAUSED=$(hash_of paused.bin)
add() { # NAME [extra params]
  rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$SRC/$1.torrent")\"${2:+,$2}}" >/dev/null
}
ns_web() { sudo ip netns exec "$NS-peer" setpriv --reuid="$(id -u)" --regid="$(id -g)" --init-groups python3 -I "$PEER" web "$SRC" $PEER_ADDR 8000 1500000; }
ns_web >>"$W/web.log" 2>&1 &
web=$!

# udisks unmounts where the drive was mounted: here, the test's own namespace.
mkdir -p "$W/shim"
printf '#!/bin/sh\nexec sudo -n nsenter -t %s -m umount "$4"\n' "$$" >"$W/shim/udisksctl"
chmod +x "$W/shim/udisksctl"
IN_NS_ENV=("PATH=$W/shim:$PATH" "ECHO_APP_ENGINE_RESTART=sudo -n systemctl restart $UNIT")

engine_pid() { sudo systemctl show -p MainPID --value "$UNIT"; }
answers() { until_true 60 rpc session_get >/dev/null 2>&1; }
start_unit "$HOME_DIR"; answers || { echo "the engine's unit didn't answer"; exit 1; }
cp "$SRC/seeding.bin" "$DL/"; sync
add web.bin
add seeding.bin
add paused.bin '"paused":true'
check "one is seeding" until_true 60 is "$SEEDING" status 6
open_window "$SRC/paused.bin.torrent"
close_window
check "the helper is running" test -n "$(helper_pid)"

downloading() { is "$WEB" status 4 && [[ $(t "$WEB" webseeds_sending_to_us) != 0 ]]; }
as_it_was() { [[ $(t "$WEB" status) == [46] ]] && is "$SEEDING" status 6 && is "$PAUSED" status 0; }
no_errors() { is "$WEB" error 0 && is "$SEEDING" error 0 && is "$PAUSED" error 0; }
released() { ! mountpoint -q "$MNT" && [[ -z $(sudo losetup -j "$IMG") ]]; }
restarts=0
for ((round = 1; round <= ROUNDS; round++)); do
  echo "round $round"
  check "downloading from the web seed" until_true 90 downloading
  sleep "$((RANDOM % 3)).$((RANDOM % 10))"
  before=$(engine_pid)
  if ((round == 7)); then
    # Another program on the drive: named, the drive stays, all goes on.
    sh -c 'cd "$1" && exec sleep 100' sh "$MNT" &
    busy=$!
    cli eject >"$W/eject.txt" 2>&1
    tail -n1 "$W/cli.log" >>"$W/eject.txt"
    check "another program is named: $(cat "$W/eject.txt")" grep -q "^sleep is still using ECHO TEST eject" "$W/eject.txt"
    check "and the drive is left mounted" mountpoint -q "$MNT"
    check "what ran goes on" until_true 90 as_it_was
    kill "$busy"; wait "$busy" 2>/dev/null; busy=
    continue
  fi
  if ((round == 9)); then
    # A program started with a mount namespace of its own (a sandbox, a
    # container, another test) has a copy of the mount: unmounting here leaves
    # the drive held, so it is named and never called safe to unplug.
    setsid sudo -n unshare -m --propagation private sleep 100 &
    busy=$!
    sleep 1
    cli eject >"$W/eject.txt" 2>&1
    code=$?
    tail -n1 "$W/cli.log" >>"$W/eject.txt"
    check "a copy of the mount elsewhere is named: $(cat "$W/eject.txt")" grep -q "^sleep is still using ECHO TEST eject" "$W/eject.txt"
    check "and it isn't called safe" test "$code" != 0
    kill "$busy"; wait "$busy" 2>/dev/null; busy=
    mountpoint -q "$MNT" || mount_drive
    check "what ran is running again" until_true 120 as_it_was
    continue
  fi
  cli eject >"$W/eject.txt" 2>&1
  code=$?
  [[ $(engine_pid) == "$before" ]] || restarts=$((restarts + 1))
  check "ejected: $(cat "$W/eject.txt")" test $code = 0 -a "$(cat "$W/eject.txt")" = "Safe to unplug ECHO TEST eject"
  check "nothing has the filesystem any more" released
  check "nothing written to the empty folder" test -z "$(ls -A "$MNT")"
  [[ -z $(ls -A "$MNT") ]] || sudo find "$MNT" -printf "%y %s %u %TT %p\n" | head
  if ((round % 5 == 0)); then
    # Mounted again with the engine stopped; the kernel may reuse the number.
    stop_unit
    mount_drive
    start_unit "$HOME_DIR"; answers
  else
    mount_drive
  fi
  check "what ran is running again, the paused one isn't" until_true 120 as_it_was
  check "with no errors" until_true 30 no_errors
done
echo "rounds: $ROUNDS, engine restarted to let go: $restarts"
check "the engine was restarted at least once" test "$restarts" -gt 0

echo "failures: $failures"
exit $((failures > 0))
