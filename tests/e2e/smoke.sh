#!/usr/bin/env bash
#
# Cross-process OMB smoke test: OpenMix driver -> real bridge -> mock console.
#
#   tests/e2e/smoke.sh
#
# WHAT THIS PROVES THAT THE UNIT TESTS CANNOT
# ------------------------------------------
# tests/test_presonus_protocol.cpp proves the driver speaks OMB to a stub
# written in this repo. It cannot prove the driver and the BRIDGE agree: both
# were written from the same schema, and a shared misreading would satisfy
# both sides at once. This is the only thing in either repo that puts the two
# real implementations on one socket and then checks the far end.
#
# The far end is the shim's mock console, which decodes the PreSonus bytes with
# its own reader and logs what it decoded. So the assertions below are made
# against what the CONSOLE SIDE understood -- not against a driver read-back,
# which would assert on the value we just set and pass for free.
#
# THE CHAIN
#   omb_smoke_driver (this repo, C++/Qt)
#     -> OMB / NDJSON over TCP
#   TheatricalPresonus bridge (the shim, node)     [src/index.ts, unmodified]
#     -> UCNET over TCP
#   mock StudioLive 32SX (the shim, node)          [scripts/mock-console.mjs]
#
# D-007: this crosses the repo boundary at RUNTIME ONLY. No build dependency,
# no shared tree. The shim is located by env var or relative path, and if it is
# not there the script SKIPS rather than fails, so CI without the shim is green.
#
# Env:
#   SHIM_DIR    path to the TheatricalPresonus checkout (default ../TheatricalPresonus)
#   BUILD_DIR   path to the CMake build dir holding omb_smoke_driver
#   OMB_PORT    bridge OMB port (default 10099)
#   KEEP_LOGS   set to 1 to keep the temp logs on success

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FORK_ROOT="$(cd "$HERE/../.." && pwd)"
SHIM_DIR="${SHIM_DIR:-$(cd "$FORK_ROOT/.." && pwd)/TheatricalPresonus}"
OMB_PORT="${OMB_PORT:-10099}"
MOCK_PORT="${MOCK_PORT:-53000}"
CHANNEL="${CHANNEL:-9}"

skip() {
  echo "SKIP: $*"
  echo "      (this is not a failure - the smoke test needs the shim checkout and node)"
  exit 0
}

# --- locate everything, and skip cleanly if any of it is missing -------------
command -v node >/dev/null 2>&1 || skip "node is not on PATH"
[ -d "$SHIM_DIR" ] || skip "shim checkout not found at $SHIM_DIR (set SHIM_DIR)"
[ -f "$SHIM_DIR/scripts/mock-console.mjs" ] || skip "no mock console at $SHIM_DIR/scripts/mock-console.mjs"
[ -f "$SHIM_DIR/src/index.ts" ] || skip "no bridge entrypoint at $SHIM_DIR/src/index.ts"
[ -d "$SHIM_DIR/node_modules" ] || skip "shim dependencies not installed (run npm install in $SHIM_DIR)"

DRIVER=""
for cand in \
  "${BUILD_DIR:-}/tests/omb_smoke_driver" \
  "$FORK_ROOT/build/tests/omb_smoke_driver" \
  "$FORK_ROOT/build/omb_smoke_driver"; do
  [ -n "$cand" ] && [ -x "$cand" ] && DRIVER="$cand" && break
done
[ -n "$DRIVER" ] || skip "omb_smoke_driver not built (cmake --build <dir> --target omb_smoke_driver, or set BUILD_DIR)"

# --- ports must be free, or the failure is unreadable ------------------------
# src/index.ts binds udp/10023 for the X32 shim as well as the OMB port. If
# either is taken the bridge exits with EADDRINUSE during startup and the only
# symptom is "bridge exited during startup", which sends you looking in the
# wrong place. Check first and say exactly what is in the way.
port_busy() { lsof -nP -iTCP:"$1" -sTCP:LISTEN >/dev/null 2>&1; }
udp_busy()  { lsof -nP -iUDP:"$1" >/dev/null 2>&1; }

if port_busy "$OMB_PORT"; then
  echo "FAIL: tcp/$OMB_PORT is already in use - a bridge is probably still running."
  lsof -nP -iTCP:"$OMB_PORT" -sTCP:LISTEN | tail -n +2
  echo "      kill it, or run with OMB_PORT=<other>"
  exit 1
fi
if udp_busy 10023; then
  echo "FAIL: udp/10023 (the X32 shim's port, which src/index.ts also binds) is in use."
  lsof -nP -iUDP:10023 | tail -n +2
  echo "      kill the running bridge before re-running this script"
  exit 1
fi

TMP="$(mktemp -d)"
MOCK_LOG="$TMP/mock.log"
BRIDGE_LOG="$TMP/bridge.log"
DRIVER_LOG="$TMP/driver.log"
MOCK_PID=""
BRIDGE_PID=""

# Kill a process AND its children. `npx`/`npm exec` spawns the real node
# process as a child, so killing the recorded PID alone leaves a bridge running
# that still holds udp/10023 and the OMB port -- which then makes the NEXT run
# of this script die with EADDRINUSE. That is not hypothetical: it is exactly
# how this script failed on its second run, and the leak was in the cleanup,
# not in the bridge.
kill_tree() {
  local pid="$1"
  [ -n "$pid" ] || return 0
  pkill -TERM -P "$pid" 2>/dev/null
  kill -TERM "$pid" 2>/dev/null
}

cleanup() {
  kill_tree "$BRIDGE_PID"
  kill_tree "$MOCK_PID"
  # Give them a moment to release their sockets, then insist.
  sleep 0.5
  pkill -KILL -P "$BRIDGE_PID" 2>/dev/null
  kill -KILL "$BRIDGE_PID" 2>/dev/null
  wait 2>/dev/null
  if [ "${KEEP_LOGS:-0}" = "1" ] || [ "${FAILED:-0}" = "1" ]; then
    echo "logs kept in $TMP"
  else
    rm -rf "$TMP"
  fi
}
trap cleanup EXIT

fail() {
  FAILED=1
  echo "FAIL: $*"
  echo "--- bridge log (tail) ---"; tail -20 "$BRIDGE_LOG" 2>/dev/null
  echo "--- mock log (tail) ---";   tail -30 "$MOCK_LOG" 2>/dev/null
  echo "--- driver log ---";        cat "$DRIVER_LOG" 2>/dev/null
  exit 1
}

echo "shim:   $SHIM_DIR"
echo "driver: $DRIVER"

# --- 1. mock console --------------------------------------------------------
node "$SHIM_DIR/scripts/mock-console.mjs" --port "$MOCK_PORT" --verbose > "$MOCK_LOG" 2>&1 &
MOCK_PID=$!
sleep 1
kill -0 "$MOCK_PID" 2>/dev/null || fail "mock console died on startup"

# --- 2. the real bridge, pointed at the mock --------------------------------
# src/index.ts UNMODIFIED. It brings up the X32 shim on udp/10023 and the OMB
# server on tcp/$OMB_PORT against the same featherbear client, which is exactly
# the arrangement a show runs.
(
  cd "$SHIM_DIR" &&
  PRESONUS_HOST=127.0.0.1 OMB_PORT="$OMB_PORT" npx tsx src/index.ts
) > "$BRIDGE_LOG" 2>&1 &
BRIDGE_PID=$!

for i in $(seq 1 60); do
  grep -q "OMB server listening" "$BRIDGE_LOG" 2>/dev/null && break
  kill -0 "$BRIDGE_PID" 2>/dev/null || fail "bridge exited during startup"
  sleep 0.5
done
grep -q "OMB server listening" "$BRIDGE_LOG" || fail "bridge never reported 'OMB server listening' within 30s"
echo "bridge up"

# The mock's own log is the oracle. Clear the marker point so the assertions
# below only see writes caused by THIS run, not by the connect prologue.
MARK=$(wc -l < "$MOCK_LOG")

# --- 3. the driver ----------------------------------------------------------
"$DRIVER" 127.0.0.1 "$OMB_PORT" "$CHANNEL" > "$DRIVER_LOG" 2>&1
DRIVER_EXIT=$?
[ "$DRIVER_EXIT" -eq 0 ] || fail "driver harness exited $DRIVER_EXIT"

sleep 0.5
NEW="$(tail -n +"$((MARK + 1))" "$MOCK_LOG")"

# --- 4. assert on what the CONSOLE decoded ----------------------------------
# Exact values, not "a write happened".

# -6.0 dB through the firmware fader table is wire 0.576. If the driver had
# sent a 0..1 value, or the bridge had skipped the table, this is a different
# number -- which is the whole point of asserting the console-side value and
# not a round-trip.
FADER_LINE="$(echo "$NEW" | grep "PV line/ch${CHANNEL}/volume" | tail -1)"
[ -n "$FADER_LINE" ] || fail "console saw no volume write for ch${CHANNEL}"
FADER_VAL="$(echo "$FADER_LINE" | sed 's/.*= *//')"
awk -v v="$FADER_VAL" 'BEGIN { exit !(v > 0.5755 && v < 0.5765) }' \
  || fail "ch${CHANNEL} volume: expected wire ~0.576 for -6.0 dB, console decoded $FADER_VAL"
echo "ok: console decoded volume $FADER_VAL for -6.0 dB (expected ~0.576)"

MUTE_LINE="$(echo "$NEW" | grep "PV line/ch${CHANNEL}/mute" | tail -1)"
[ -n "$MUTE_LINE" ] || fail "console saw no mute write for ch${CHANNEL}"
MUTE_VAL="$(echo "$MUTE_LINE" | sed 's/.*= *//')"
[ "$MUTE_VAL" = "1" ] || fail "ch${CHANNEL} mute: expected 1 (silent), console decoded $MUTE_VAL"
echo "ok: console decoded mute $MUTE_VAL"

# `username`, not `name`. Which key a channel name lands on is a PreSonus fact
# the driver must not know; this asserts the bridge applied it.
NAME_LINE="$(echo "$NEW" | grep "PS line/ch${CHANNEL}/username" | tail -1)"
[ -n "$NAME_LINE" ] || fail "console saw no username write for ch${CHANNEL} (did it go to .name?)"
echo "$NAME_LINE" | grep -q '"SmokeTest"' \
  || fail "ch${CHANNEL} username: expected \"SmokeTest\", got: $NAME_LINE"
echo "ok: console decoded username SmokeTest"

# No error frames anywhere: a driver/server disagreement would surface as a
# refusal rather than a wrong value, and that must fail the run too.
grep -qi "refused\|not_implemented\|bad_field\|out_of_range" "$DRIVER_LOG" \
  && fail "driver reported a refusal - see $DRIVER_LOG"

echo ""
echo "PASS: driver -> bridge -> console round trip, all three setters landed"
exit 0
