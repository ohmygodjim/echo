#!/bin/bash
# A real engine swap: the updater replaces a running older engine with the
# pinned one, and the torrents are as before. Offline, in its own namespace:
# the new source comes from the cache that bin/build filled.
#
#   tests/bundle/upgrade.sh OLD_ENGINE [BUILD_DIR]
#
# OLD_ENGINE is a built echo-torrent-engine of an older release, for example from
#   cmake -DVERSION=4.1.4 -DCOMMIT=<its tag's commit> -DCACHE_DIR=... \
#         -DWORK_DIR=... -P engine/build-engine.cmake
set -euo pipefail

if [[ ${1:-} != --inside ]]; then
  repo="$(cd "$(dirname "$0")/../.." && pwd)"
  old="$(realpath "$1")"
  build="$(realpath "${2:-$repo/build}")"
  cache="$(sed -n 's/^ECHO_TORRENT_ENGINE_CACHE:PATH=//p' "$build/CMakeCache.txt")"
  # A Unix socket's path may be 107 bytes at most: keep TMPDIR short.
  work="$(mktemp -d "${TMPDIR:-/tmp}/echo-torrent-upgrade.XXXXXX")"
  trap 'find "$work" -depth -delete' EXIT
  . "$repo/tests/system/guard.sh"
  refuse_real echo-torrent-engine-test "$work" "$work/config/rpc.sock" || exit 1
  version="$(sed -n 's/^set(ENGINE_VERSION "\(.*\)")$/\1/p' "$repo/engine/version.cmake")"
  commit="$(sed -n 's/^set(ENGINE_COMMIT "\([0-9a-f]*\)").*/\1/p' "$repo/engine/version.cmake")"
  mkdir -p "$work/old"
  # The recipe as an installed Echo has it: the app never looks in the source.
  cmake --install "$build" --prefix "$work/prefix" >/dev/null
  cp "$old" "$work/old/echo-torrent-engine"
  unshare --user --map-current-user --keep-caps --net --pid --fork --kill-child --mount-proc \
    "$0" --inside "$work" "$version" "$commit" "$cache" "$build"
  exit
fi

shift
work=$1 version=$2 commit=$3 cache=$4 build=$5
ip link set lo up
# A stand-in tunnel: an engine not tied to one isn't started, so never replaced.
ip link add surfshark0 type dummy
ip addr add 10.14.0.2/16 dev surfshark0
ip link set surfshark0 up
export ECHO_APP_CONFIG_DIR="$work/config" ECHO_TEST_OLD_ENGINE="$work/old/echo-torrent-engine"
export ECHO_TEST_RECIPE="$work/prefix/lib/echo-torrent/recipe"
export ECHO_TEST_NEW_VERSION="$version" ECHO_TEST_NEW_COMMIT="$commit" ECHO_TEST_CACHE="$cache" QT_QPA_PLATFORM=offscreen
# It builds an engine, which can outlast QtTest's five minutes a test.
export QTEST_FUNCTION_TIMEOUT=1200000
mkdir -p "$work/config/engine"
printf '{"rpc-enabled":true,"rpc-bind-address":"unix:%s","rpc-socket-mode":"0600","rpc-authentication-required":false,"dht-enabled":false,"lpd-enabled":false,"port-forwarding-enabled":false,"bind-address-ipv4":"10.14.0.2","bind-address-ipv6":"2001:db8::1","download-dir":"%s"}' \
  "$work/config/rpc.sock" "$work" >"$work/config/engine/settings.json"
"$build/updater_tests" realEngineUpgrade
