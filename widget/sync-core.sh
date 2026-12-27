#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
src="$script_dir/core"
dst="$script_dir/echotorrent.bar/core"

rm -rf "$dst"
mkdir -p "$dst/i18n"
cp "$src/EchoCore.qml" "$src/EchoGlyph.qml" "$src/EchoPopupContent.qml" "$dst/"
cp "$src/i18n/en.json" "$dst/i18n/"
