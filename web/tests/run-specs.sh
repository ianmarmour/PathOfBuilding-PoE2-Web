#!/bin/sh
# Run upstream's spec suite (spec/System) with a Lua VM, one process per
# spec file as busted does, and print a summary.
#   web/tests/run-specs.sh [lua] [outdir]
# lua defaults to web/tests/build/lua (make -C web/tests); pass a LuaJIT
# binary (with lua-utf8 on LUA_CPATH) to get reference results, then
# compare the per-test PASS/FAIL lines of the two output directories.
# Exits with failure when a test fails that is not in known-failures.txt,
# nor in the file named by REFERENCE (the failed.txt of a run with
# upstream's LuaJIT: tests upstream's own code fails at the moment).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
lua=${1:-$here/build/lua}
case $lua in /*) ;; *) lua=$(pwd)/$lua ;; esac
out=${2:-$here/build/specs}
mkdir -p "$out"
case $out in /*) ;; *) out=$(pwd)/$out ;; esac
jobs=${JOBS:-$(nproc 2>/dev/null || echo 2)}
cd "$here/../../src"
ls ../spec/System/*_spec.lua | xargs -P "$jobs" -I{} sh -c \
  '"$0" ../web/tests/minibusted.lua "$1" < /dev/null > "$2/$(basename "$1").log" 2>&1 || true' \
  "$lua" {} "$out"
cat "$out"/*.log | grep -E '^(PASS|FAIL|SKIP) ' | cut -d' ' -f1 | sort | uniq -c
# Failures not in known-failures.txt (tests upstream fails as well)
grep -h '^FAIL ' "$out"/*.log | sed -E 's/^FAIL //; s/^([^:]+ :: .*) :: .*$/\1/' | sort -u > "$out/failed.txt" || true
{ grep -v '^#' "$here/known-failures.txt"; [ -z "${REFERENCE:-}" ] || cat "$REFERENCE"; } | sort -u > "$out/known.txt"
comm -23 "$out/failed.txt" "$out/known.txt" > "$out/new-failures.txt"
if [ -s "$out/new-failures.txt" ]; then
  echo "New failures:"
  cat "$out/new-failures.txt"
  exit 1
fi
echo "No failures beyond known-failures.txt${REFERENCE:+ and the reference run}"
