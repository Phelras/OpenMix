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
  PRESONUS_HOST=127.0.0.1 OMB_PORT="$OMB_PORT" \
  SCENE_MAP="7=01.Majestic.proj/07.ActTwo.scn" \
  npx tsx src/index.ts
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

# --- 5. THE 24-GROUP PROOF ---------------------------------------------------
# DCA 20 is unreachable by any X32 client: that protocol has 8 DCAs and no
# bit 19. This assertion is the acceptance test for the entire premise of the
# native driver -- if it passes, the driver reaches something the shim
# structurally cannot.
#
# Membership lives on the GROUP side: filtergroup/ch{G}/line{N}.
# claims:filtergroup/chG/lineN|ps.wire->ps.display  [CAP]
DCA_LINES="$(echo "$NEW" | grep "PV filtergroup/ch20/line${CHANNEL}")"
[ -n "$DCA_LINES" ] || fail "console saw NO write to filtergroup/ch20/line${CHANNEL} - DCA 20 unreachable"

FIRST_DCA="$(echo "$DCA_LINES" | head -1 | sed 's/.*= *//')"
[ "$FIRST_DCA" = "1" ] || fail "assign to DCA 20: expected 1.0, console decoded $FIRST_DCA"
echo "ok: ch${CHANNEL} assigned to DCA 20 - a group NO X32 client can address"

# The shadow diff: assign, re-push the identical mask, then remove. That is
# exactly THREE writes to this slot... no: exactly TWO. The re-push must emit
# nothing at all.
#
# WOULD FAIL IF: the diff were missing (3 writes - a per-cue flood) or the
# removal were swallowed because the shadow lagged the console (1 write - the
# accumulation bug that put two actors on one fader).
DCA_WRITE_COUNT="$(echo "$DCA_LINES" | wc -l | tr -d ' ')"
[ "$DCA_WRITE_COUNT" = "2" ] \
  || fail "expected exactly 2 writes to filtergroup/ch20/line${CHANNEL} (assign, remove; the identical re-push must emit none), saw $DCA_WRITE_COUNT:
$DCA_LINES"
echo "ok: re-pushing an unchanged mask emitted zero writes (2 total, not 3)"

LAST_DCA="$(echo "$DCA_LINES" | tail -1 | sed 's/.*= *//')"
[ "$LAST_DCA" = "0" ] || fail "removal from DCA 20: expected 0.0, console decoded $LAST_DCA (stuck member?)"
echo "ok: removal from DCA 20 landed as 0 - not a stuck member"

# DCA mute and name, on a group above 8.
DCA_MUTE="$(echo "$NEW" | grep "PV filtergroup/ch20/mute" | tail -1 | sed 's/.*= *//')"
[ "$DCA_MUTE" = "1" ] || fail "DCA 20 mute: expected 1, console decoded '${DCA_MUTE}'"
echo "ok: DCA 20 mute landed"

# `name`, NEVER `username` - filtergroup has no username key at all, so the
# line-channel pattern would write a nonexistent key and fail SILENTLY.
echo "$NEW" | grep "PS filtergroup/ch20/name" | grep -q '"HighGroup"' \
  || fail "DCA 20 name: expected \"HighGroup\" at filtergroup/ch20/name (did it go to username?)"
echo "ok: DCA 20 name landed at filtergroup/ch20/name"

# dca.fader must NOT have been sent. It has no established dB law and the
# bridge answers not_implemented; the driver must not fabricate a frame that is
# refused on every call.
echo "$NEW" | grep -q "filtergroup/ch20/volume" \
  && fail "a DCA volume write reached the console - dca.fader has no verified dB law and must not be sent"
echo "ok: no DCA volume write (dca.fader correctly stayed unsent)"

# --- 6. FAT CHANNEL: exact firmware-wire values ------------------------------
# Every expected value below is derived INDEPENDENTLY from the firmware-declared
# range and curve family, not by running the bridge's converter - a value
# computed with the code under test agrees with itself by construction
# (LESSONS §5). And these are read off what the MOCK CONSOLE decoded, not a
# driver read-back: the console does not echo these writes, so a read-back would
# assert on stale state and pass for free.
expect_wire() { # key, expected, tolerance, label
  local line val
  line="$(echo "$NEW" | grep "PV line/ch${CHANNEL}/$1" | tail -1)"
  [ -n "$line" ] || fail "console saw no write to line/ch${CHANNEL}/$1 ($4)"
  val="$(echo "$line" | sed 's/.*= *//')"
  awk -v v="$val" -v e="$2" -v t="$3" 'BEGIN { exit !(v > e-t && v < e+t) }' \
    || fail "$4: expected wire ~$2, console decoded $val"
  echo "ok: $4 -> wire $val (expected ~$2)"
}

# eq gain -6 dB through linear -15..15  => (-6+15)/30
expect_wire "eq/eqgain2" 0.3 0.0005 "EQ band 2 gain -6 dB"
# eq freq 2500 Hz through log 36..18000 => ln(2500/36)/ln(500)
expect_wire "eq/eqfreq2" 0.6823483 0.0005 "EQ band 2 freq 2500 Hz"
# eq Q 4.873 through the firmware skew (1/k = 4.307429 from mid 0.6).
# THE HARDWARE ANCHOR: claims:line/chN/eq/eqqB records ps.wire 0.8442 -> 4.873
# [FW], and an operator read 4.87 off the surface at that wire.
expect_wire "eq/eqq2" 0.8441944 0.0005 "EQ band 2 Q 4.873 [CAP-anchored]"
# ...and a Q that DISCRIMINATES. The anchor above cannot: at Q 4.873 the
# firmware skew and the old piecewise-log differ by 0.0003, inside tolerance -
# a negative control that swapped the curves passed it. At Q 0.5 they differ by
# 0.125 (skew 0.47476 vs log 0.34949). LESSONS §4: never probe a curve at its
# fixed point.
expect_wire "eq/eqq3" 0.4747603 0.0005 "EQ band 3 Q 0.5 [discriminates skew from log]"
# comp threshold -24 dB through linear -56..0 => 32/56
expect_wire "comp/threshold" 0.5714286 0.0005 "comp threshold -24 dB"
# comp ratio 4:1 => 1 - 1/4
expect_wire "comp/ratio" 0.75 0.0005 "comp ratio 4:1"
# attack/release: skew curves with a `mid`, the hardest conversions in the block
# and the ones a presence check cannot pin. Derived from the firmware ranges in
# SECONDS (attack 0.0002..0.15 mid 0.02; release 0.0025..0.9 mid 0.15). A
# transposed pair would read 0.15936 and 0.92631 - far outside tolerance.
expect_wire "comp/attack" 0.3929601 0.0005 "comp attack 10 ms"
expect_wire "comp/release" 0.4582088 0.0005 "comp release 120 ms"
# hpf 80 Hz through log 24..1000 => ln(80/24)/ln(41.667)
expect_wire "filter/hpf" 0.3228068 0.0005 "HPF 80 Hz"

echo "$NEW" | grep -q "PV line/ch${CHANNEL}/eq/eqallon" || fail "console saw no eq.eqallon write"
echo "ok: EQ section enable landed"

# --- 7. THE TWO THAT MUST NOT REACH THE CONSOLE ------------------------------
# comp makeup: the console's makeup domain has never been calibrated and makeup
# MOVES LEVEL. claims:line/chN/comp/gain is open.
echo "$NEW" | grep -q "line/ch${CHANNEL}/comp/gain" \
  && fail "a comp makeup write reached the console - its dB domain is uncalibrated and it moves level"
echo "ok: no comp makeup write (uncalibrated, correctly dropped)"

# ch.gain: the trim -> digitalgain/preampgain dispute, reopened as D-010 and
# waiting on an ears test. Writing EITHER is how +10.1 dB of trim once became
# 60 dB of gain on four live mics.
echo "$NEW" | grep -qE "line/ch${CHANNEL}/(preampgain|digitalgain)" \
  && fail "a gain write reached the console - ch.gain is DISPUTED (D-010) and must write neither target"
echo "ok: no preampgain/digitalgain write (ch.gain correctly refused)"

# --- 8. SCENE RECALL: the mapped index lands, the unmapped one is REFUSED ----
# The index -> (project, scene) map is VENUE CONFIG (#15/#16), passed to the
# bridge above as SCENE_MAP. Index 7 is mapped; 99 deliberately is not.
echo "$NEW" | grep -q "JM RestorePreset presets/proj/01.Majestic.proj/07.ActTwo.scn" \
  || fail "console did not receive the mapped scene recall (index 7 -> 01.Majestic.proj/07.ActTwo.scn)"
echo "ok: scene index 7 recalled 01.Majestic.proj/07.ActTwo.scn on the console"

# An UNMAPPED index must produce NO recall at all. Guessing a scene, or silently
# no-op'ing, are both worse than refusing: recall is a routing action and a
# wrong one re-patches a live desk mid-show.
if [ "$(echo "$NEW" | grep -c "JM RestorePreset")" != "1" ]; then
  fail "expected exactly ONE recall (the mapped one); an unmapped index must not reach the console:
$(echo "$NEW" | grep "JM RestorePreset")"
fi
echo "ok: unmapped scene index 99 produced NO console recall (refused, not guessed)"
grep -q "scene.recall index 99 has no mapping" "$DRIVER_LOG" \
  || fail "the unmapped index was not refused with an error naming it"
echo "ok: the refusal names the index and says the map is venue config"

# --- 9. METERING ------------------------------------------------------------
# Display-only, and both full scale and slot mapping are still provisional
# (#18) - so this asserts the STREAM EXISTS and is subscribed, not that any
# particular value is correct. Asserting a level would be asserting a number
# nobody has calibrated.
grep -q "OMB meter stream started" "$BRIDGE_LOG" \
  || fail "the driver never subscribed to metering (bridge saw no meters.sub)"
echo "ok: driver subscribed to metering on connect"
grep -q "metering: full scale and slot mapping are BOTH PROVISIONAL" "$BRIDGE_LOG" \
  || fail "the bridge did not log the metering caveats at startup"
echo "ok: bridge logged the provisional full-scale/slot-mapping caveats"

# No error frames anywhere: a driver/server disagreement would surface as a
# refusal rather than a wrong value, and that must fail the run too.
# ...except the scene.recall refusal, which is required above.
if grep -qi "refused\|not_implemented\|bad_field\|out_of_range" "$DRIVER_LOG" &&
   ! grep -q "scene.recall index 99" "$DRIVER_LOG"; then
  fail "driver reported an UNEXPECTED refusal - see $DRIVER_LOG"
fi
if grep -vi "scene.recall index 99" "$DRIVER_LOG" | grep -qi "not_implemented\|bad_field"; then
  fail "driver reported an unexpected not_implemented/bad_field - see $DRIVER_LOG"
fi

echo ""
echo "PASS: driver -> bridge -> console round trip, all three setters landed"
exit 0
