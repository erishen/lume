#!/bin/sh
# P3-1 regression (host tree): the DSL route envelope must fail closed on a
# header value carrying bytes that are illegal in an HTTP field (UTF-8 here),
# and must keep working for ASCII machine-readable markers.
#
# A Chinese notice going into `headers` used to reach the wire verbatim:
# C copies bytes, so the response was malformed rather than rejected, and
# often after the handler had already committed a row. The bridge now
# rejects before writing a single header byte; safe projects put human-
# readable text in `body` and keep headers ASCII-only.
#
# Real server required: registers two routes in a scratch .lume module,
# exercises both over loopback HTTP, and asserts:
#   - UTF-8 header value  -> 500, generic error, no X-Notice on the wire
#   - ASCII header value  -> 200, header emitted verbatim
# Also runs --check on the fixture before starting the server.

set -eu
cd "$(dirname "$0")/.."

BIN=./bin/lume
if [ ! -x "$BIN" ]; then
    echo "FAIL header-byte-gate: build the binary first (make all)"
    exit 1
fi

PORT=8997
TMP=$(mktemp -d)
trap 'kill "$PID" 2>/dev/null || true; lsof -ti tcp:$PORT 2>/dev/null | xargs kill -9 2>/dev/null || true; rm -rf "$TMP"' 0
trap 'exit 1' 1 2 3 15

# Proxy guard: loopback probes must bypass http_proxy (a proxy answers 502
# with rc=0, which would silently turn ready-loops and status asserts green).
export NO_PROXY="127.0.0.1,localhost${NO_PROXY:+,$NO_PROXY}"
export no_proxy="$NO_PROXY"

# Written via Python so the file carries real UTF-8 bytes: \uXXXX escapes are
# not decoded by the DSL lexer (they stay literal ASCII 'u4e2d'), which would
# make this gate pass for the wrong reason.
python3 - "$TMP/headers.lume" <<'PY'
import sys
p = sys.argv[1]
text = '''server {
  port = 8997;
  access_log = "/tmp/lume-header-byte-gate.log";
}

// Safe: ASCII machine-readable marker in a header.
get "/ok", (req) => {
  return { status: 200, type: "text/plain", body: "ok",
           headers: { "X-Data-Protection": "consent-required; pii-encrypted" } };
};

// Unsafe: human-readable Chinese text in a header value. Must fail closed.
get "/utf8", (req) => {
  return { status: 200, type: "text/plain", body: "should not reach the wire",
           headers: { "X-Notice": "中文通知" } };
};
run();
'''
open(p, 'w', encoding='utf-8').write(text)
PY

"$BIN" --check "$TMP/headers.lume" > "$TMP/check.out" 2>&1 || {
    echo "FAIL header-byte-gate: fixture did not type check:"
    cat "$TMP/check.out"
    exit 1
}

"$BIN" "$TMP/headers.lume" > "$TMP/server.log" 2>&1 &
PID=$!
ready=0
i=0
while [ "$i" -lt 200 ]; do
    curl -s -m 1 "http://127.0.0.1:$PORT/ok" > /dev/null 2>&1 && ready=1 && break
    i=$((i + 1))
    sleep 0.15
done
if [ "$ready" -ne 1 ]; then
    echo "FAIL header-byte-gate: server never came up:"
    cat "$TMP/server.log"
    exit 1
fi

# 1) ASCII marker still emitted verbatim.
OK_HEAD=$(curl -s -i -m 5 "http://127.0.0.1:$PORT/ok")
printf '%s' "$OK_HEAD" | grep -qi '^X-Data-Protection: consent-required; pii-encrypted' || {
    echo "FAIL header-byte-gate: ASCII header missing/mangled:"
    printf '%s\n' "$OK_HEAD"
    exit 1
}
printf '%s' "$OK_HEAD" | grep -q '^HTTP/1.1 200' || {
    echo "FAIL header-byte-gate: /ok not 200"
    exit 1
}

# 2) UTF-8 header value -> clean rejection, no header on the wire.
BAD_HEAD=$(curl -s -i -m 5 "http://127.0.0.1:$PORT/utf8")
printf '%s' "$BAD_HEAD" | grep -q '^HTTP/1.1 500' || {
    echo "FAIL header-byte-gate: UTF-8 header not rejected with 500:"
    printf '%s\n' "$BAD_HEAD"
    exit 1
}
printf '%s' "$BAD_HEAD" | grep -qi 'X-Notice' && {
    echo "FAIL header-byte-gate: rejected header still reached the wire:"
    printf '%s\n' "$BAD_HEAD"
    exit 1
}
printf '%s' "$BAD_HEAD" | grep -q 'should not reach the wire' && {
    echo "FAIL header-byte-gate: handler body was served despite bad header"
    exit 1
}

echo "ok   header-byte-gate: ASCII header emitted, UTF-8 header fail-closed (500, no header on wire)"
