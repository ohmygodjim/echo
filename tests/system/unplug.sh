#!/bin/bash
# A drive pulled out mid-download and mid-fill, and put back, for real: the
# engine's unit as shipped, the window closed, only the helper watching. The
# drive is a loop image behind device-mapper, so that pulling it makes every
# read and write fail, as a yanked cable does. Run bin/build first. Uses sudo.
set -uo pipefail
. "$(dirname "$0")/netns.sh"
private_media
ECHO_TEST_MNT="/media/ECHO TEST yank"
. "$(dirname "$0")/drive.sh"

SOCK="/run/$UNIT/rpc.sock"
IMG="$T/yank.img"
DM="${ECHO_TEST_DM:-echo-test-yank}"
loops=()

# Behind a megabyte of nothing, so that only the mapper device carries the
# filesystem's UUID, as only the partition does on a real drive.
plug() { # suffix
  local loop sectors
  loop=$(sudo losetup -f --show "$IMG")
  loops+=("$loop")
  sectors=$(($(stat -c %s "$IMG") / 512 - 2048))
  sudo dmsetup create "$DM$1" --table "0 $sectors linear $loop 2048"
  DEV="/dev/mapper/$DM$1"
}
make_drive() {
  mkdir -p "$T" "$MNT"
  rm -f "$IMG"; truncate -s 6G "$IMG"
  plug ""
  sudo mkfs.exfat -q -L ECHOYANK "$DEV" >/dev/null
  sudo udevadm trigger --settle "$DEV"
  sudo mount -o uid="$(id -u)",gid="$(id -g)" "$DEV" "$MNT"
}
unplug() {
  local sectors; sectors=$(sudo blockdev --getsz "$DEV")
  sudo dmsetup suspend --noflush --nolockfs "$DM"
  sudo dmsetup load "$DM" --table "0 $sectors error"
  sudo dmsetup resume "$DM"
  sudo umount -l "$MNT"
}
replug() {
  sudo dmsetup remove --deferred "$DM"
  plug -back
  sudo udevadm trigger --settle "$DEV"
  sudo mount -o uid="$(id -u)",gid="$(id -g)" "$DEV" "$MNT"
}

remove_all() {
  stop_unit
  tear_down
  sudo ip netns del "$NS-peer" 2>/dev/null
  sudo dmsetup remove --retry "$DM-late" 2>/dev/null
  sudo dmsetup remove --retry "$DM-back" 2>/dev/null
  sudo dmsetup remove --retry "$DM" 2>/dev/null
  local loop
  for loop in "${loops[@]}"; do sudo losetup -d "$loop" 2>/dev/null; done
  rm -f "${T:?}/yank.img"
  rm -rf "${T:?}/destdir"
  rmdir "$MNT" "${T:?}/media" "$T" 2>/dev/null
}
trap remove_all EXIT

set_up
tunnel_down; tunnel_with_peer
make_source run.bin $((300 * 1000 * 1000))
make_source big.bin $SIZE
make_source paused.bin 3000000
make_source film.mkv 5000000
make_source linux.iso 6000000
RUN=$(hash_of run.bin) BIG=$(hash_of big.bin) PAUSED=$(hash_of paused.bin)
FILM=$(hash_of film.mkv) ISO=$(hash_of linux.iso)
add() { # NAME [extra params]
  rpc torrent_add "{\"metainfo\":\"$(base64 -w0 "$SRC/$1.torrent")\"${2:+,$2}}" >/dev/null
}

start_unit "$HOME_DIR"
until_true 30 rpc session_get >/dev/null 2>&1 || { echo "the engine's unit didn't answer"; exit 1; }
cp "$SRC/film.mkv" "$SRC/linux.iso" "$DL/"; sync
add film.mkv
add linux.iso
add paused.bin '"paused":true'
add run.bin '"sequential_download":true'
check "film complete" until_true 60 is "$FILM" status 6
check "iso complete" until_true 60 is "$ISO" status 6
seed run.bin 12000000
check "run.bin is downloading" until_true 60 part_over "$DL/run.bin.part" 20000000

open_window "$SRC/big.bin.torrent"
check "big.bin is being filled" until_true 30 part_over "$DL/big.bin.part" 150000000
close_window
check "the helper is running" test -n "$(helper_pid)"

echo "1. Pulled out, mid-download and mid-fill"
unplug
stopped() { is "$RUN" status 0 && is "$FILM" status 0 && is "$ISO" status 0; }
check "everything on it is stopped" until_true 30 stopped
sleep 8
check "nothing is written to the empty mount point" test -z "$(ls -A "$MNT")"
state="$CONFIG/prepare.json"
noted() { python3 -I -c 'import json,sys
d=json.load(open(sys.argv[1]))["drives"][sys.argv[2]]; print(sys.argv[3] in d["resume"])' "$state" "$MNT" "$1"; }
engine_pid() { sudo systemctl show -p MainPID --value "$UNIT"; }
# The engine's own view of the mounts. A mount it kept would hold the drive busy.
engine_has_drive() { sudo grep -q 'ECHO\\040TEST\\040yank' "/proc/$(engine_pid)/mountinfo"; }
check "the engine has let go of the drive" test "$(engine_has_drive && echo held)" = ""
check "noted to resume: the download" test "$(noted "$RUN")" = True
check "noted to resume: the seeding non-film" test "$(noted "$ISO")" = True
check "not noted: the finished film" test "$(noted "$FILM")" = False
check "not noted: the paused one" test "$(noted "$PAUSED")" = False
cli status --json >"$W/status.json"
check "status: drive not mounted" grep -q '"driveMounted":false' "$W/status.json"

echo "2. Put back"
replug
running() { [[ $(t "$1" status) == [46] ]]; }
check "the download resumes" until_true 90 running "$RUN"
check "the seeding non-film resumes" until_true 60 running "$ISO"
check "the film stays as it was" is "$FILM" status 0
check "the paused one stays paused" is "$PAUSED" status 0
check "the fill goes on and starts" until_true 120 running "$BIG"
seed big.bin
check "run.bin finishes" until_true 180 is "$RUN" percent_done 1.0
check "big.bin finishes" until_true 180 is "$BIG" percent_done 1.0
sync
check "run.bin's content is right" cmp -s "$SRC/run.bin" "$DL/run.bin"
check "big.bin's content is right" cmp -s "$SRC/big.bin" "$DL/big.bin"

echo "3. The engine sees the returned drive, and can still file a film on it"
check "the returned drive is in the engine's view" engine_has_drive
rpc torrent_set_location "{\"ids\":[\"$FILM\"],\"location\":\"$MNT/Movies/A Film\",\"move\":true}" >/dev/null
check "the engine moves it into the film library" until_true 60 test -f "$MNT/Movies/A Film/film.mkv"
check "and it is gone from the downloads" test ! -e "$DL/film.mkv"

echo "4. Ejected cleanly while the engine runs"
rpc torrent_stop >/dev/null
close_window
kill "$(helper_pid)" 2>/dev/null
stop_seeders
sleep 3
sync
check "it unmounts" sudo umount "$MNT"
check "and nothing in the engine holds it" test "$(engine_has_drive && echo held)" = ""
# A device nobody has mounted can be opened exclusively.
check "the device is free" sudo dmsetup remove --retry "$DM-back"

echo "5. The engine is stopped with torrents running, and starts without the drive"
active() { [[ $(sudo systemctl show -p ActiveState --value "$UNIT") == active ]]; }
answers() { until_true 30 rpc session_get >/dev/null 2>&1; }
stop_unit
plug -late
sleep 1
sudo udevadm trigger --settle "$DEV"
sudo mount -o uid="$(id -u)",gid="$(id -g)" "$DEV" "$MNT"
start_unit "$HOME_DIR"; answers
# A download with nothing of it yet: started without its files, it would make them.
make_source later.bin 4000000
LATER=$(hash_of later.bin)
add later.bin
rpc torrent_start "{\"ids\":[\"$RUN\",\"$ISO\",\"$LATER\"]}" >/dev/null
running() { [[ $(t "$1" status) == [46] ]]; }
check "running before the stop" until_true 60 running "$RUN"
check "the new download is running too" until_true 30 running "$LATER"
stop_unit
start_unit "$HOME_DIR"; answers
check "started again with the drive there, nothing is paused" until_true 20 running "$RUN"
check "and nothing was listed as held" test ! -e "$CONFIG/engine/held-for-drive.json"
stop_unit
sudo umount "$MNT"
# The worst case: an empty mount folder that you could write into.
check "the empty mount folder is writable" test -w "$MNT" -a -z "$(ls -A "$MNT")"
start_unit "$HOME_DIR"
check "it starts without the drive" until_true 30 active
check "and answers" answers
sleep 5
paused() { is "$RUN" status 0 && is "$ISO" status 0 && is "$LATER" status 0 && is "$PAUSED" status 0; }
check "what was on the drive is paused" paused
check "nothing is being checked" is "$RUN" recheck_progress 0.0
open_window "$SRC/later.bin.torrent"
sleep 5
close_window
check "the helper has taken the list" until_true 30 test ! -e "$CONFIG/engine/held-for-drive.json"
check "noted to resume: the download" test "$(noted "$RUN")" = True
check "noted to resume: the new one" test "$(noted "$LATER")" = True
check "not noted: the paused one" test "$(noted "$PAUSED")" = False
cli status --json >"$W/status.json"
check "status: drive not mounted, engine running" grep -q '"driveMounted":false' "$W/status.json"
cli resume-all >/dev/null 2>&1 || true
sleep 8
check "still paused" paused
check "nothing is written into the empty mount folder" test -z "$(ls -A "$MNT")"
sudo mount -o uid="$(id -u)",gid="$(id -g)" "$DEV" "$MNT"
check "the download resumes" until_true 90 running "$RUN"
check "the new one resumes" until_true 60 running "$LATER"
check "the seeding non-film resumes" until_true 60 running "$ISO"
check "the paused one stays paused" is "$PAUSED" status 0
check "the drive is in its view" engine_has_drive

echo "6. Ejected while torrents are running on it"
# A new one, still downloading when the eject comes, its file open.
make_source busy.bin 60000000
BUSY=$(hash_of busy.bin)
add busy.bin
seed busy.bin 400000
has_open() { sudo ls -l "/proc/$(engine_pid)/fd" | grep -q 'ECHO TEST yank'; }
check "the engine is writing to the drive" until_true 60 has_open
sync
# What any eject would meet, sandbox or not: the engine has files open there.
check "while it runs the drive is held" test "$(sudo umount "$MNT" 2>/dev/null && echo went)" = ""
close_window
open_window "$SRC/later.bin.torrent"
close_window
mkdir -p "$W/shim"
printf '#!/bin/sh\nexec sudo -n nsenter -t %s -m umount "$4"\n' "$$" >"$W/shim/udisksctl"
chmod +x "$W/shim/udisksctl"
kill "$(helper_pid)" 2>/dev/null
until_true 10 test -z "$(helper_pid)"
IN_NS_ENV=("PATH=$W/shim:$PATH" "ECHO_APP_ENGINE_RESTART=sudo -n systemctl restart $UNIT")
cli eject >"$W/eject.txt" 2>&1
check "eject says it is safe to unplug: $(cat "$W/eject.txt")" grep -qx "Safe to unplug ECHO TEST yank" "$W/eject.txt"
all_stopped() { is "$RUN" status 0 && is "$BUSY" status 0 && is "$ISO" status 0; }
check "everything on it is stopped" until_true 30 all_stopped
check "it is unmounted" test "$(mountpoint -q "$MNT"; echo $?)" != 0
# The unit's own empty folder stays in its view; the drive's filesystem mustn't.
check "the engine holds nothing of it" test "$(sudo grep -c 'ECHO\\040TEST\\040yank.* - exfat ' "/proc/$(engine_pid)/mountinfo")" = 0
check "the device is free" test "$(sudo dmsetup info -c --noheadings -o open "$DM-late" | tr -d ' ')" = 0
sleep 5
check "it stays stopped, nothing written to the empty folder" test -z "$(ls -A "$MNT")"
sudo mount -o uid="$(id -u)",gid="$(id -g)" "$DEV" "$MNT"
check "replugged, the download resumes" until_true 90 running "$BUSY"
stop_seeders
kill "$(helper_pid)" 2>/dev/null
stop_unit

echo "failures: $failures"
exit $((failures > 0))
