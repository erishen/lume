#!/bin/sh
# P20-5 (host tree): progressive map construction.
#
# `let m = { a: 1 }; m.b = 2;` used to fail with "type has no field 'b'"
# even though the runtime map is open and put()/with already worked. The
# checker now grows an anonymous struct's shape in place on member assign;
# named structs keep the strict typo-catching rule. The host has only the
# interpreter emitter, so this gate pins checker + runtime behavior here
# (core's tests/native-consistency.lume pins all three emitters).

set -eu
cd "$(dirname "$0")/.."

BIN=./bin/lume
if [ ! -x "$BIN" ]; then
    echo "FAIL progressive-map-gate: build the binary first (make all)"
    exit 1
fi

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' 0
trap 'exit 1' 1 2 3 15

printf '%s\n' \
  'type Point = { x: int, y: int };' \
  'func main() {' \
  '  let m = { a: 1 };' \
  '  m.b = 2;' \
  '  m.c = "three";' \
  '  print(m.a + m.b);' \
  '  print(m.c);' \
  '  let e = {};' \
  '  e.x = 9;' \
  '  e.y = 8;' \
  '  print(e.x + e.y);' \
  '}' \
  'main();' > "$TMP/ok.lume"

OUT=$("$BIN" "$TMP/ok.lume" 2>/dev/null)
# Windows builds run stdout in text mode: \n arrives as \r\n under MSYS2.
# Normalize before comparing (no-op on POSIX lanes).
OUT=$(printf '%s' "$OUT" | tr -d '\r')
[ "$OUT" = "3
three
17" ] || {
    echo "FAIL progressive-map-gate: unexpected output:"
    printf '%s\n' "$OUT"
    exit 1
}

# --check must accept the same file (the shape grew in the checker too).
"$BIN" --check "$TMP/ok.lume" > /dev/null 2>&1 || {
    echo "FAIL progressive-map-gate: --check rejected progressive construction"
    exit 1
}

# A named struct still rejects an unknown field (typo catching preserved).
printf '%s\n' \
  'type Point = { x: int, y: int };' \
  'func main() { let p: Point = { x: 1, y: 2 }; p.z = 3; }' \
  'main();' > "$TMP/named.lume"
if "$BIN" --check "$TMP/named.lume" > "$TMP/named.out" 2>&1; then
    echo "FAIL progressive-map-gate: named struct accepted an unknown field"
    exit 1
fi
grep -Fq "type has no field 'z'" "$TMP/named.out" || {
    echo "FAIL progressive-map-gate: wrong named-struct diagnostic:"
    cat "$TMP/named.out"
    exit 1
}

echo "ok   progressive-map-gate: map grows step by step, named struct stays strict"
