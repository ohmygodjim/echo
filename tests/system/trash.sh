#!/bin/bash
# The trash on an ext4 and an exFAT filesystem of its own, restored by the
# desktop's trash. Usage: tests/system/trash.sh [build-dir]. Needs sudo -n for
# the loop mounts only.
set -euo pipefail

build=$(realpath "${1:-build}")
dir=${ECHO_TEST_DIR:-$HOME/echo-trash-test}
[[ ! -e $dir ]] || { echo "$dir is in the way" >&2; exit 1; }

cleanup() {
  for fs in ext4 exfat; do
    ! mountpoint -q "$dir/$fs" || sudo -n umount "$dir/$fs" || sudo -n umount -l "$dir/$fs"
  done
  # Nothing is removed while something is still mounted below.
  mountpoint -q "$dir/ext4" || mountpoint -q "$dir/exfat" || rm -rf -- "$dir"
}
trap cleanup EXIT

mkdir -p "$dir"/{ext4,exfat,share,home,run}
chmod 700 "$dir/run"
truncate -s 64M "$dir/ext4.img" "$dir/exfat.img"
mkfs.ext4 -q -E root_owner="$(id -u):$(id -g)" "$dir/ext4.img"
mkfs.exfat "$dir/exfat.img" >/dev/null
sudo -n mount -o loop "$dir/ext4.img" "$dir/ext4"
sudo -n mount -o "loop,uid=$(id -u),gid=$(id -g),fmask=0022,dmask=0022" "$dir/exfat.img" "$dir/exfat"

status=0
for fs in ext4 exfat; do
  echo "== $fs"
  # The real drives are hidden, and the session bus and its trash are our own.
  timeout 120 bwrap --dev-bind / / --tmpfs /media --tmpfs /run/media --die-with-parent -- \
    env -u GITHUB_PERSONAL_ACCESS_TOKEN -u DBUS_SESSION_BUS_ADDRESS XDG_DATA_HOME="$dir/share" \
    XDG_RUNTIME_DIR="$dir/run" QT_QPA_PLATFORM=offscreen ECHO_TEST_DRIVE="$dir/$fs" ECHO_TEST_FS="$fs" \
    ECHO_TEST_HOME_FILES="$dir/home" ECHO_TEST_RESTORE="${ECHO_TEST_RESTORE:-}" \
    dbus-run-session -- "$build/safefile_tests" trashOnARealDriveCanBeRestored || status=1
done
exit "$status"
