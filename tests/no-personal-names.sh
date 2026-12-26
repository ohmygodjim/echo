#!/bin/bash
# Fails if a file here names whoever runs the tests, or holds a path into a
# real home: Echo is for anyone's machine. No name is listed here; it comes from
# the account. The licence names its owner, and may.
set -euo pipefail
cd "$(dirname "$0")/.."
git rev-parse --is-inside-work-tree >/dev/null 2>&1 || exit 77
found=0

# The homes the tests make up.
if git grep -nIE '/home/[A-Za-z]' -- . ':!tests/no-personal-names.sh' |
  grep -vE '/home/(u|x|someone|somebody|demo)([^A-Za-z0-9_-]|$)'; then
  found=1
fi

name="$(id -un)"
case "$name" in
  root | runner | tester | builder | build | nobody | user | test | demo | echo) ;;
  ???*)
    word="(^|[^A-Za-z])$name([^A-Za-z]|$)"
    if git grep -niIE "$word" -- . ':!LICENSE'; then found=1; fi
    if git ls-files | grep -iE "$word"; then found=1; fi
    ;;
esac
exit "$found"
