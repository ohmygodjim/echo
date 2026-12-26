# Sourced before a test starts anything: it must never be handed the installed
# Echo's unit, socket or folders. A network or mount namespace does not keep a
# program off the engine's socket, which is a file: only the config folder
# (ECHO_APP_CONFIG_DIR) and these names do.
# refuse_real UNIT DIR... (a unit name, then every folder or socket to be used)
refuse_real() {
  local unit="${1%.service}" home path real
  shift
  case "$unit" in
    echo-torrent-engine | echo-torrent-prepare)
      echo "refusing: $unit is the installed Echo's unit" >&2
      return 1 ;;
  esac
  # Not $HOME, which a test may have moved.
  home="$(getent passwd "$(id -u)" | cut -d: -f6)"
  for path in "$@"; do
    [[ -n $path ]] || { echo "refusing: an empty path" >&2; return 1; }
    path="$(realpath -m -- "$path")"
    for real in /run/echo-torrent-engine /etc/echo-torrent "$home/.config/echo-torrent" "$home/.local/state/echo-torrent" \
      "$home/.local/share/echo-torrent-release" "$home/.config/systemd" "$home/.local/share/systemd"; do
      real="$(realpath -m -- "$real")"
      # Inside one of them, or one of them inside it.
      if [[ $path/ == "$real/"* || $real/ == "${path%/}/"* ]]; then
        echo "refusing: $path would reach the installed Echo's $real" >&2
        return 1
      fi
    done
  done
}
