#!/bin/sh
# GC knob regression (host tree): LUME_GC_CEILING / LUME_GC_REQUEST_BYTES must
# be parsed, must reach the VM, and must actually change behaviour.
#
# Why this gate exists: both knobs were added after a deployment where one
# handler allocated in proportion to the data it touched, each of 24 prefork
# workers held ~100MB, and the container filled to its 2GB limit without ever
# coming back. Tuning that from the outside (docker-compose env) is only safe
# if the two numbers are observable and honoured, so this gate asserts:
#
#   1. defaults         -> ceiling 16MiB, request 2MiB (no env set)
#   2. overrides        -> ceiling 1M, request 128K, threshold clamped at the
#                          ceiling instead of doubling past it
#   3. request boundary -> a route allocating ~181KB per request collects at
#                          the END of every request when the knob is 128K:
#                          gc_collections grows and gc_pending stays small,
#                          instead of the pending total climbing to the ceiling
#   4. ceiling 0        -> reported as 0, i.e. "no upper bound" (old behaviour)
#
# Real server required (vm_init reads the environment at fork time, so a
# --check run proves nothing). vm_stats() is the observation surface; it is
# host-only, which is also why this gate lives in the host tree.

set -eu
cd "$(dirname "$0")/.."

BIN=./bin/lume
if [ ! -x "$BIN" ]; then
    echo "FAIL gc-knobs-gate: build the binary first (make all)"
    exit 1
fi

PORT=8994
TMP=$(mktemp -d)
PID=
# free_port : kill whatever still holds $PORT. lsof is not on every CI image
# (and its absence must not turn into a failed gate), hence the guard.
free_port() {
    if command -v lsof > /dev/null 2>&1; then
        lsof -ti tcp:$PORT 2>/dev/null | xargs kill -9 2>/dev/null || true
    fi
}

trap 'kill "$PID" 2>/dev/null || true; free_port; rm -rf "$TMP"' 0
trap 'exit 1' 1 2 3 15

export NO_PROXY="127.0.0.1,localhost${NO_PROXY:+,$NO_PROXY}"
export no_proxy="$NO_PROXY"

fail() {
    echo "FAIL gc-knobs-gate: $*"
    [ -f "$TMP/server.log" ] && tail -20 "$TMP/server.log"
    exit 1
}

cat > "$TMP/gc.lume" <<'LUME'
// An explicit server block keeps this fixture off the repo's default port and
// worker count: without it the binary falls back to the tree's own app config
// (llm-router + MCP servers), which is both slow and irrelevant here.
server {
  port = 8994;
  workers = 1;
}

// ~181KB of transient strings per request: enough that one request crosses a
// 128K request-boundary threshold while leaving the default 2MB knob alone.
func alloc_once() {
  let s = "x";
  let i = 0;
  while (i < 14) { s = s + s; i = i + 1; }
  let n = 0;
  let j = 0;
  while (j < 17) { let t = substr(s, 0, 4096) + str(j); n = n + len(t); j = j + 1; }
  return n;
}

get "/stats", (req) => {
  return { status: 200, type: "application/json", body: stringify(vm_stats()) };
};

get "/alloc", (req) => {
  return { status: 200, type: "text/plain", body: str(alloc_once()) };
};

run();
LUME

"$BIN" --check "$TMP/gc.lume" > "$TMP/check.out" 2>&1 || {
    echo "FAIL gc-knobs-gate: fixture did not type check:"
    cat "$TMP/check.out"
    exit 1
}

# jget <field> : read one numeric field out of the /stats JSON on stdin.
jget() {
    python3 -c 'import json,sys; print(int(json.load(sys.stdin)[sys.argv[1]]))' "$1"
}

# stop_server : the prefork parent does not always act on a plain SIGTERM
# within the gate's patience, and `wait` on a live child blocks forever — so
# escalate on a bounded loop instead of relying on signal disposition.
stop_server() {
    [ -n "$PID" ] || return 0
    kill "$PID" 2>/dev/null || true
    i=0
    while kill -0 "$PID" 2>/dev/null && [ "$i" -lt 20 ]; do
        sleep 0.1
        i=$((i + 1))
    done
    kill -9 "$PID" 2>/dev/null || true
    free_port
    wait "$PID" 2>/dev/null || true
    PID=
    sleep 0.2
}

# start_server [env assignments...] : (re)start the fixture on $PORT and wait.
start_server() {
    stop_server
    env "$@" "$BIN" "$TMP/gc.lume" > "$TMP/server.log" 2>&1 &
    PID=$!
    i=0
    while [ "$i" -lt 200 ]; do
        curl -s -m 1 "http://127.0.0.1:$PORT/stats" > /dev/null 2>&1 && return 0
        i=$((i + 1))
        sleep 0.15
    done
    fail "server never came up with: $*"
}

stats() { curl -s -m 5 "http://127.0.0.1:$PORT/stats" || fail "/stats did not answer"; }

# --- 1. defaults --------------------------------------------------------
start_server
S=$(stats)
[ "$(printf '%s' "$S" | jget gc_ceiling_bytes)" = "16777216" ] \
    || fail "default ceiling is not 16MiB: $S"
[ "$(printf '%s' "$S" | jget gc_request_bytes)" = "2097152" ] \
    || fail "default request-boundary threshold is not 2MiB: $S"
echo "ok   defaults: ceiling 16MiB, request 2MiB"

# --- 2. overrides, threshold clamped at the ceiling ---------------------
start_server LUME_GC_CEILING=1M LUME_GC_REQUEST_BYTES=128K
S=$(stats)
[ "$(printf '%s' "$S" | jget gc_ceiling_bytes)" = "1048576" ] \
    || fail "1M ceiling not parsed: $S"
[ "$(printf '%s' "$S" | jget gc_request_bytes)" = "131072" ] \
    || fail "128K request knob not parsed: $S"
echo "ok   overrides: ceiling 1M (suffix parsed), request 128K"

# --- 3. request-boundary collection actually fires ---------------------
BEFORE=$(printf '%s' "$S" | jget gc_collections)
i=0
while [ "$i" -lt 8 ]; do
    curl -s -m 10 "http://127.0.0.1:$PORT/alloc" > /dev/null || fail "/alloc did not answer"
    i=$((i + 1))
done
S=$(stats)
AFTER=$(printf '%s' "$S" | jget gc_collections)
PENDING=$(printf '%s' "$S" | jget gc_pending_bytes)
THRESH=$(printf '%s' "$S" | jget gc_threshold_bytes)
CEIL=$(printf '%s' "$S" | jget gc_ceiling_bytes)

# 8 requests x ~181KB is ~1.4MB, ten times the 128K knob: if the boundary
# collection did not run, collections would not move past the single
# allocation-triggered collection.
[ "$AFTER" -gt "$BEFORE" ] \
    || fail "gc_collections did not grow across 8 x ~181KB requests (before=$BEFORE after=$AFTER)"
[ "$PENDING" -lt 1048576 ] \
    || fail "gc_pending_bytes $PENDING did not fall back under 1MiB: boundary collection is not releasing"
[ "$THRESH" -le "$CEIL" ] \
    || fail "gc_threshold_bytes $THRESH grew past the $CEIL ceiling"
echo "ok   request boundary: collections $BEFORE -> $AFTER, pending ${PENDING}B, threshold ${THRESH}B <= ceiling ${CEIL}B"

# --- 4. ceiling 0 means unbounded (the old behaviour) ------------------
start_server LUME_GC_CEILING=0
S=$(stats)
[ "$(printf '%s' "$S" | jget gc_ceiling_bytes)" = "0" ] \
    || fail "LUME_GC_CEILING=0 was not reported as 0 (unbounded): $S"
echo "ok   ceiling 0: reported as unbounded"

echo "PASS gc-knobs-gate"
