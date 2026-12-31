# The drive tests on the installed Echo (realrig.sh): the throwaway user's real
# engine unit, watcher, helper service and polkit rule, with a loop-mounted
# exFAT drive under /media. Source it after realrig.sh.

T=/var/tmp/echo-drive # the image and what the sources are made from
. "$REPO/tests/system/drive.sh"

# drive.sh's own names, pointed at the installed Echo.
W="$T/run"
HOME_DIR="$THOME"
CONFIG="$HOME_DIR/.config/echo-torrent"
SOCK=/run/echo-torrent-engine/$TUSER/rpc.sock
DL="$MNT/Downloads"
SRC="$T/src"
PEER="$RIG/peer.py"
APP=/usr/bin/echo-torrent

# A mount option giving what is on the drive to the throwaway user.
owner() { echo "uid=$(id -u "$TUSER"),gid=$(id -g "$TUSER")"; }
mount_drive() { sudo mount -o "loop,$(owner)" "$IMG" "$MNT" && udevadm settle; }
make_drive() {
  mkdir -p "$T" "$MNT"
  chown "$TUSER:" "$MNT"
  mountpoint -q "$MNT" && return
  [[ -f $IMG ]] || { truncate -s 8G "$IMG" && mkfs.exfat -q -L ECHOTEST "$IMG" >/dev/null; }
  mount_drive
}

# The user's own session: the helper is its real user unit.
session() {
  local uid; uid=$(id -u "$TUSER")
  env XDG_RUNTIME_DIR=/run/user/$uid DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/bus "$@"
}
in_ns() { # in_ns pidfile command...: as the user, on this machine
  local pidfile="$1"; shift
  session runuser -u "$TUSER" -- env HOME="$HOME_DIR" PATH=/usr/local/bin:/usr/bin \
    ECHO_APP_SERVICE=echotorrent.SystemTest.p$$ QT_QPA_PLATFORM=offscreen "${IN_NS_ENV[@]}" \
    sh -c 'echo $$ >"$0"; exec "$@"' "$pidfile" "$@"
}

# seed NAME [rate] [only the first this many pieces]: from the far end of the VPN.
seed() {
  W sh -c 'echo $$ >"$0"; exec "$@"' "$W_DIR/seed-$1.pid" \
    python3 -I "$PEER" seed "$SRC/$1" 10.14.0.2 51415 --from "$PEER_ADDR" --rate "${2:-0}" --upto "${3:-0}" \
    >>"$W_DIR/seed.log" 2>&1 &
  seeders+=("$W_DIR/seed-$1.pid")
}

# drive.sh's, but waiting for what the window starts: the helper is a user unit
# here, not the window's own child, so it isn't there at once.
open_window() {
  if window_up; then
    in_ns "$W/hand.pid" "$APP" open "$@" >>"$W/window.log" 2>&1
  else
    in_ns "$W/window.pid" "$APP" open "$@" >>"$W/window.log" 2>&1 &
    sleep 1
  fi
  until_true 30 pgrep -f "^$APP prepare\$" >/dev/null
}

# The machine, the user, the drive and the lock, as a new install sets them up.
set_up() {
  rm -rf "${T:?}"
  mkdir -p "$W" "$SRC"
  chmod 755 "$T" "$SRC"
  W_DIR="$W" # realrig.sh's W() runs in the world; drive.sh's $W is a folder
  rig_up
  chown "$TUSER:" "$W"
  make_drive
  as_user mkdir -p "$DL" "$MNT/Movies"
  EXTRA_SETTINGS='"dht-enabled":false,"utp-enabled":false,"download-queue-enabled":false' \
    write_settings 10.14.0.2 2001:db8::1 "$DL"
  as_user sh -c 'printf "{\"downloadDir\":\"%s\",\"moviesDir\":\"%s\",\"mount\":\"%s\"}\n" "$1" "$2" "$3" >"$0"' \
    "$CONFIG/echo-torrent.json" "$DL" "$MNT/Movies" "$MNT"
  loginctl enable-linger "$TUSER"
  until_true 20 test -S "/run/user/$(id -u "$TUSER")/bus" || { echo "no session for $TUSER" >&2; exit 1; }
  # No desktop here: a window would wait on a portal that can't start.
  session runuser -u "$TUSER" -- systemctl --user mask --quiet xdg-desktop-portal.service
  lock_setup "$DL" "$MNT/Movies" || exit 1
}

tear_down() {
  stop_seeders
  close_window
  session runuser -u "$TUSER" -- systemctl --user stop echo-torrent-prepare.service 2>/dev/null
  local pid; pid=$(helper_pid); [[ -n $pid ]] && kill "$pid" 2>/dev/null
  stop_unit
  loginctl disable-linger "$TUSER" 2>/dev/null
  loginctl terminate-user "$TUSER" 2>/dev/null
  mountpoint -q "$MNT" && sudo umount -l "$MNT"
  [[ -n ${KEEP:-} ]] || rm -rf "${T:?}"
  rmdir "${MNT:?}" 2>/dev/null
}
