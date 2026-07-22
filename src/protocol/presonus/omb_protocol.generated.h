// VENDORED from the shim repo - DO NOT EDIT.
//   source:    shim:data/omb_schema.json  (schema 1.2)
//   generator: shim:scripts/gen-omb.mjs
//   vendored:  2026-07-21 (re-vendor: 1.1 -> 1.2; makeupDb and eq band `on`
//              become OPTIONAL - the bridge cannot apply either, see their notes)
//
// Regenerate in the shim, copy here. Fork builds standalone (D-007).

#pragma once

// GENERATED FILE — DO NOT EDIT.
//
// Edit data/omb_schema.json and re-run scripts/gen-omb.mjs.
// Hand edits are overwritten and will fail the generated-files test.
//
// Protocol: OMB — OpenMix <-> Bridge protocol
// Schema version: 1.2
// Source: data/omb_schema.json
// Generator: scripts/gen-omb.mjs
//
// No timestamp appears in this file on purpose: regenerating an unchanged
// schema must produce identical bytes, so that a diff always means a real
// protocol change. The schema version above is the thing that moves.
//
// VENDORED FILE. This header is generated in the TheatricalPresonus bridge
// repo, which owns the schema, and checked in here so the fork builds
// standalone from a fresh clone. There is no build-time path dependency
// between the two repos (D-007: three projects, no intermingling). To change
// the protocol, edit the schema THERE, regenerate, and copy this file across —
// do not patch it locally, or the two ends drift silently, which is the
// failure the whole generator exists to prevent.
//
// Plain C++17. No Qt types, no third-party headers — a deliberate constraint
// so the fork stays trivially buildable.

#include <cstdint>

#define OMB_PROTO_MAJOR 1
#define OMB_PROTO_MINOR 2
#define OMB_SCHEMA_VERSION "1.2"

namespace omb {

// Loopback ONLY. Both processes run on the same theater Mac; binding wider
// would expose console control to the house network.
constexpr char kBindAddress[] = "127.0.0.1";
constexpr int kDefaultPort = 10099;
constexpr char kPortEnv[] = "OMB_PORT";

// A line that fails to parse gets an `error` frame with code `parse`, then
// that connection closes. No resync heuristics: this is loopback TCP, so
// corruption means a bug, not a lossy link. The SERVER logs it, drops that one
// client, and keeps running — ac80e6b: one malformed packet must never kill
// the bridge.
constexpr char kFraming[] = "ndjson";

// Mismatch is fatal — see error code `version`. [omb]
constexpr int kProtoMajor = 1;

// Minor mismatch is tolerated. A higher minor may send ops the peer does not
// know; the peer answers `unknown_op` and both continue. [omb]
constexpr int kProtoMinor = 2;

// SYMMETRIC by design. Both sides ping. This is deliberately unlike the X32's
// one-directional 24 s rule, where OpenMix silently dropped us because only IT
// was being watched — that cost a session (docs/PROTOCOL.md §1.3).
// [openmix:docs/presonus/DRIVER_SPEC.md §5.2 @987d579]
constexpr int kPingIntervalMs = 2000;

// Total silence, either direction, in either direction's judgement. ANY frame
// counts as traffic — meter and fader events included. Three missed pings.
// [openmix:docs/presonus/DRIVER_SPEC.md §5.2 @987d579]
constexpr int kDeadAfterMs = 6000;

// Exponential backoff, capped. Mirrors the transport OpenMix already ships.
// [openmix:src/protocol/transport/TcpTransport.h:53-60 @987d579]
constexpr int kReconnectMaxBackoffMs = 30000;

// X32 native is 50 ms. OpenMix's need is scribble-strip monitoring, not
// sample-accurate metering. [openmix:docs/presonus/DRIVER_SPEC.md §6 @987d579]
constexpr int kMeterDefaultRateMs = 100;

// THE -inf SENTINEL, and it is a NUMBER, not the string "-inf". DRIVER_SPEC
// §4.1 wrote `db:-95..10 | "-inf"`; that is corrected here. OpenMix already
// defines this exact constant for exactly this reason ("JSON cannot carry an
// infinity"), so carrying the upstream sentinel verbatim means the driver
// translates nothing. The bridge maps it to ps.wire 0.0 —
// claims:line/chN/volume|ps.wire->ps.display, exact at both ends.
// [openmix:src/core/LevelDb.h:12 @987d579]
constexpr double kNegInfDb = -999.0;

// At or below this, a level IS -inf. Levels arriving between NEG_INF_DB and
// MIN_DB are legal and mean -inf. [openmix:src/core/LevelDb.h:18 @987d579]
constexpr double kMinDb = -95.0;

// Top of throw. Matches the console:
// claims:line/chN/volume|ps.wire->ps.display 5-point table ends (1, 10).
// [openmix:src/core/LevelDb.h:15 @987d579]
constexpr double kMaxDb = 10.0;

// StudioLive 32SX. [openmix:docs/presonus/DRIVER_SPEC.md §2 caps.inputChannels
// @987d579]
constexpr int kInputChannels = 32;

// 24 filtergroups x 64 line slots, from a real capture. NOT 8 — the 8 ceiling
// was the X32 protocol, never OpenMix, whose core is genuinely dynamic.
// Reaching all 24 is a headline reason the driver exists (D-001).
// [claims:filtergroup/chG/lineN|ps.wire->ps.display]
constexpr int kDcaGroups = 24;

// Bands are 1-based. [openmix:docs/presonus/DRIVER_SPEC.md §4.1 ch.eq.band
// @987d579]
constexpr int kEqBands = 4;

// A level at or below kMinDb IS minus infinity. OpenMix's own NEG_INF_DB
// (-999) is the canonical sentinel and travels over OMB verbatim, so the
// driver translates nothing — JSON cannot carry an infinity, and a string
// sentinel would put an encoding decision back inside the driver.
constexpr bool isNegInfDb(double db) { return db <= kMinDb; }

// ---------------------------------------------------------------------------
// Op names
// ---------------------------------------------------------------------------

// both · id:none — First frame each way. Nothing else may precede it.
// Both sides send it unprompted on connect; neither waits for the other's. A
// major mismatch is answered with error `version` and the connection closes.
constexpr char kOpHello[] = "hello";

// both · id:none — Liveness probe. Symmetric — both sides send it every
// PING_INTERVAL_MS.
// Answered with pong. Any frame resets the peer's DEAD_AFTER_MS timer, so a
// busy link never needs a ping.
constexpr char kOpPing[] = "ping";

// both · id:none — Reply to ping.
constexpr char kOpPong[] = "pong";

// bridge->driver · id:echo — A request succeeded and has no payload to return.
constexpr char kOpOk[] = "ok";

// both · id:echo-optional — A request failed, or the framing broke.
// `id` is present when the offending frame carried a readable one — code
// `parse` is precisely the case where it cannot.
constexpr char kOpError[] = "error";

// driver->bridge · id:request — Set an input channel's fader.
// Bridge: dB -> ps.wire via the firmware FADER_TABLE, then
// setChannelVolumeLinear(wire*100).
constexpr char kOpChFader[] = "ch.fader";

// driver->bridge · id:request — Mute or unmute an input channel.
// `muted: true` means silent. Stated because the X32 wire is inverted (/mix/on
// 1 = UNmuted) and conflating the two mutes on unmute — the exact latent bug
// spun off from the `/` path (CLAUDE.md, /ch/NN/mix/on).
constexpr char kOpChMute[] = "ch.mute";

// driver->bridge · id:request — Set an input channel's scribble-strip name.
// Bridge writes PS line/ch{N}/username. `username` holds the real data; `name`
// does not — claims:line/chN/username.
constexpr char kOpChName[] = "ch.name";

// driver->bridge · id:request — Set an input channel's scribble-strip colour,
// as a PALETTE INDEX.
// CORRECTED vs an earlier draft that carried hex. setChannelColor(int channel,
// int color) hands the driver a driver-defined index
// (openmix:src/ui/ScribbleController.h:78 @987d579). Sending hex would force
// an index->hex table into the C++ driver, which is exactly the PreSonus
// knowledge the driver must not hold. The BRIDGE owns the index->hex map and
// calls setColor(hex).
constexpr char kOpChColor[] = "ch.color";

// driver->bridge · id:request — Set an input channel's preamp gain, ABSOLUTE.
// SOURCE-AWARE below this boundary, and settled: D-010. diggainactive==0
// (local analog) -> line/ch{N}/preampgain absolute; diggainactive==1 (AVB) ->
// digitalgain. The console owns that flag and flips it itself on inputsrc
// change. The baseline arithmetic is the BRIDGE's business and deliberately
// not in this protocol: an X32-style relative trim meeting an idempotent
// client re-push is what took two cues to reach maximum preamp (D-010).
// Absolute is idempotent by construction.
constexpr char kOpChGain[] = "ch.gain";

// driver->bridge · id:request — Set an input channel's high-pass filter.
// `on:false` is a distinct state from any frequency — the bridge synthesises
// off as the wire floor.
constexpr char kOpChHpf[] = "ch.hpf";

// driver->bridge · id:request — Set an input channel's pan.
// TYPED ON PURPOSE, AND THIS IS THE CLEAREST CASE IN THE PROTOCOL. Three
// different pan scales are in play across these two programs: OpenMix's
// Position is normalised -1..+1, X32 real units are +/-100, and the
// X32/PreSonus wire is 0..1 with centre 0.5. A bare number is ambiguous across
// all three, and picking wrong is not subtle — writing a real-unit centre (0)
// as a wire value is HARD LEFT (D-011, and the shim's guard exists for exactly
// this). Routing pan through raw.set would carry that number with no declared
// unit, which is the one thing this protocol exists to prevent. So it gets a
// named unit and a declared range. The driver translates OpenMix's raw
// /ch/NN/mix/pan into this op; the bridge does -1..+1 -> ps.wire, composing
// with the confirmed mapping in claims:/ch/NN/mix/pan|x32.real->ps.wire.
constexpr char kOpChPan[] = "ch.pan";

// driver->bridge · id:request — Set an input channel's delay.
// The console has per-input delay and every aux/sub/mtx output has output
// delay (operator, first-hand), so position presets have real targets here.
// OPEN BELOW THIS BOUNDARY, and only below it: X32 carries delay/on plus
// delay/time while PreSonus has a single line/ch{N}/delay, and whether delay =
// 0 means 'off' is unverified (O-003, claims:/ch/NN/delay/time). That is a
// bridge-side mapping question. The FRAME is unambiguous either way — an on
// flag and a real millisecond value — which is why the op is defined and the
// mapping is flagged rather than the whole op being deferred. The operator
// confirming per-input delay exists establishes the TARGET, not the ENCODING
// (LESSONS §13); do not implement the bridge half from that alone. Capture
// first.
constexpr char kOpChDelay[] = "ch.delay";

// driver->bridge · id:request — Enable or bypass a channel's whole EQ section.
constexpr char kOpChEqOn[] = "ch.eq.on";

// driver->bridge · id:request — Set one EQ band.
// Ranges are OpenMix's, not the console's. The bridge clamps freqHz into
// 36..18000 and logs it — claims:/ch/NN/eq/B/f|x32.real->ps.display.
constexpr char kOpChEqBand[] = "ch.eq.band";

// driver->bridge · id:request — Set a channel's compressor.
// Maps to MixerProtocol::setChannelDynamics, one frame per call. Two ranges
// here exceed the console and clamp below this boundary: releaseMs (4000 ->
// 900) and thresholdDb (-60 -> -56), both claims rows.
constexpr char kOpChDyn[] = "ch.dyn";

// driver->bridge · id:request — Set a DCA group's fader.
constexpr char kOpDcaFader[] = "dca.fader";

// driver->bridge · id:request — Mute or unmute a DCA group.
constexpr char kOpDcaMute[] = "dca.mute";

// driver->bridge · id:request — Set a DCA group's label.
// Bridge writes PS filtergroup/ch{G}/name — `name`, never `username`;
// filtergroup has no `username` key at all. The opposite of channels, which is
// why it is stated twice.
constexpr char kOpDcaName[] = "dca.name";

// driver->bridge · id:request — Set which DCA groups an input channel belongs
// to, as a bitmask.
// ABSOLUTE membership, not a delta. The bridge diffs against a write-through
// shadow and emits only the changed PV filtergroup/ch{G}/line{N} writes.
// Sending a delta here would reproduce the accumulation bug an operator found
// by watching two actors move on one fader (LESSONS §12) — no test saw it,
// because a two-character show never removes anyone from a DCA.
constexpr char kOpDcaMask[] = "dca.mask";

// driver->bridge · id:request — Set the main output fader.
// Which PreSonus target that is stays bridge configuration (MAIN_TARGET,
// default aux/ch1 — a LINKED pair whose master moves both). The driver neither
// knows nor needs to.
constexpr char kOpMainFader[] = "main.fader";

// driver->bridge · id:request — Mute or unmute the main output.
// Behaviour is settled — muting the linked FlexMix pair silences both outputs
// immediately (claims:aux/ch1/mute, OP). The raw PV byte layout is still
// unverified (#46, O-004); that is a packet question strictly below this
// boundary and does not touch the frame.
constexpr char kOpMainMute[] = "main.mute";

// driver->bridge · id:request — Recall a console scene by index.
// The bridge holds an index -> (project, scene) map because the two scene
// models differ. A show migrated from the X32 shim keeps its scene numbers
// because both fronts share that map.
constexpr char kOpSceneRecall[] = "scene.recall";

// driver->bridge · id:request — Request the full mixer state. Answered with a
// `state` frame.
// Backs MixerProtocol::refresh(), and is re-sent after every reconnect.
constexpr char kOpStateSnapshot[] = "state.snapshot";

// bridge->driver · id:echo — The full mixer state, in real units.
// Every level is dB, converted from ps.wire by the table inverse. Arrays are
// complete and index-ordered, never sparse.
constexpr char kOpState[] = "state";

// driver->bridge · id:request — Read one value by path. Answered with a
// `value` frame.
// The escape hatch behind requestParameter / requestParameterAsync. It MUST
// answer /ch/NN/grp/dca and /bus/NN/grp/dca: OpenMix's DCA sync loop builds
// those raw zero-padded OSC strings itself and never calls readChannelDcaMask
// (openmix:src/ui/DCAMappingPanel.cpp @987d579).
constexpr char kOpStateGet[] = "state.get";

// bridge->driver · id:echo — Reply to state.get.
constexpr char kOpValue[] = "value";

// driver->bridge · id:request — Write one value by path. The escape hatch
// behind sendParameter.
// Present because MixerProtocol::sendParameter is pure virtual and cue files
// may carry literal OSC paths. Everything OpenMix's core can express
// semantically has a typed op above; prefer those — a typed op cannot be
// mis-united, this cannot.
constexpr char kOpRawSet[] = "raw.set";

// driver->bridge · id:request — Subscribe to the meter event stream.
// A SUBSCRIPTION, not a query, and unlike the X32's it does NOT expire — OMB
// liveness is symmetric pinging, so there is no reason to make the client
// renew. Re-send after reconnect.
constexpr char kOpMetersSub[] = "meters.sub";

// driver->bridge · id:request — Stop the meter event stream.
constexpr char kOpMetersUnsub[] = "meters.unsub";

// bridge->driver · id:none — A fader moved on the console.
// Sourced from MS `fdrs` frames. A PARKED fader emits nothing — the console
// reports only while MOVING, so a dwell is the silence after a value, not a
// repeat of it. The driver re-emits this as channelFaderChanged.
constexpr char kOpEvFader[] = "ev.fader";

// bridge->driver · id:none — A discrete parameter changed on the console.
// OWN-WRITE SUPPRESSION IS MANDATORY AND IT IS THE BRIDGE'S JOB. PreSonus
// echoes our discrete writes back ~15-20 ms later; forwarding that echo hands
// the driver a change it just made, which re-creates the feedback shape that
// produced 482 msg/s and stopped TheatreMix connecting outright. The bridge
// suppresses by (key, value, time) memory of its own writes. The driver must
// NOT compensate — two suppressors would hide each other's failure.
constexpr char kOpEvParam[] = "ev.param";

// bridge->driver · id:none — Input meter levels, at the subscribed rate.
// Display only — it cannot affect control. The driver re-emits as channelMeter
// and the core's dead-mic detection consumes it.
constexpr char kOpEvMeters[] = "ev.meters";

// bridge->driver · id:none — The bridge<->console link changed state.
// THE TWO-HOP RULE. The driver reports ConnectionState::Connected only when
// the OMB socket is up AND this says "up". A live OMB socket to a bridge that
// has lost the console is "bridge up, console down" and stays Connecting.
// LESSONS §7: the bridge once logged `connected` on a broadcast scan probe and
// anchored a whole investigation on a signal that meant nothing. Do not let a
// component report its own health.
constexpr char kOpEvConsole[] = "ev.console";

// ---------------------------------------------------------------------------
// Error codes
// ---------------------------------------------------------------------------

// The peer's hello declares a different `proto` major. CONNECTION CLOSES.
// Refuse, do not negotiate down. Sent in reply to hello, then close. This is
// the runtime half of the anti-drift check; the other half is the
// generated-files test.
constexpr char kErrVersion[] = "version";

// A line is not valid UTF-8 JSON, or is not a JSON object, or has no string
// `op`. CONNECTION CLOSES.
// Carries no id — the id was unreadable, that being the point. Server logs and
// drops the client; it never exits.
constexpr char kErrParse[] = "parse";

// Any op other than hello arrives before the hello exchange completes.
// CONNECTION CLOSES.
// Ordering is a contract, not a courtesy: without it a version-mismatched
// peer's commands would execute before being refused.
constexpr char kErrNoHello[] = "no_hello";

// `op` is a string this implementation does not know.
// NOT fatal — this is how a minor-version-newer peer degrades gracefully.
// Echoes the id if the frame carried one.
constexpr char kErrUnknownOp[] = "unknown_op";

// The op is defined in this schema and understood, but this build of the
// bridge has not wired it up yet. `msg` carries the op name.
// ADDED IN 1.1. Deliberately DISTINCT from `unknown_op`, and the distinction
// is load-bearing: `unknown_op` means the peer has never heard of the op,
// which a driver may reasonably treat as a permanent capability gap and
// downgrade around forever. `not_implemented` means 'defined, understood, not
// built yet' — the right response is to surface it and try again after a
// bridge upgrade, never to disable the feature. Answering these with silence,
// or with a fake `ok`, is what this code exists to prevent: a cue that reports
// success and moves nothing is worse than one that fails loudly. NOT listed in
// any op's `errors` array on purpose — it is a property of a BUILD, not of an
// op, and every op can return it while a front-end is being filled in.
constexpr char kErrNotImplemented[] = "not_implemented";

// A required field is missing, or present with the wrong JSON type.
// `msg` names the offending field. Distinct from out_of_range: this is a shape
// error.
constexpr char kErrBadField[] = "bad_field";

// A numeric field is outside the range this schema declares for it.
// REFUSED, never silently clamped — a value outside the SENDER's own declared
// range is a driver bug, and clamping it would hide the bug while writing
// something plausible to a live console. Clamping to the CONSOLE's narrower
// domain is a different thing entirely, happens below this boundary, and is
// logged there.
constexpr char kErrOutOfRange[] = "out_of_range";

// The op needs the console and the bridge<->console link is down.
// The driver learns link state from ev.console and must not report Connected
// off a proxy signal (LESSONS §7 — the bridge once logged `connected` on a
// broadcast scan probe).
constexpr char kErrNotConnected[] = "not_connected";

// raw.set / state.get names a path the bridge does not map.
// An explicit refusal. The X32 shim's lesson (docs/PROTOCOL.md §1.6) is that a
// wrong answer is worse than none — but on OMB, silence is worse than both,
// because the request carries an id somebody is awaiting.
constexpr char kErrUnsupportedPath[] = "unsupported_path";

// The bridge caught an unexpected exception handling the op.
// `msg` carries a human string. The connection survives.
constexpr char kErrInternal[] = "internal";

// ---------------------------------------------------------------------------
// Field names — deduplicated across every op and struct. Use these rather
// than string literals so a rename in the schema breaks the build here.
// ---------------------------------------------------------------------------

namespace field {
constexpr char kCh[] = "ch";
constexpr char kLevelDb[] = "levelDb";
constexpr char kMuted[] = "muted";
constexpr char kName[] = "name";
constexpr char kColorIndex[] = "colorIndex";
constexpr char kDcaMask[] = "dcaMask";
constexpr char kDca[] = "dca";
constexpr char kProto[] = "proto";
constexpr char kProtoMinor[] = "protoMinor";
constexpr char kApp[] = "app";
constexpr char kAppVersion[] = "appVersion";
constexpr char kCode[] = "code";
constexpr char kMsg[] = "msg";
constexpr char kGainDb[] = "gainDb";
constexpr char kOn[] = "on";
constexpr char kFreqHz[] = "freqHz";
constexpr char kPan[] = "pan";
constexpr char kMs[] = "ms";
constexpr char kBand[] = "band";
constexpr char kType[] = "type";
constexpr char kQ[] = "q";
constexpr char kThresholdDb[] = "thresholdDb";
constexpr char kRatio[] = "ratio";
constexpr char kAttackMs[] = "attackMs";
constexpr char kReleaseMs[] = "releaseMs";
constexpr char kMakeupDb[] = "makeupDb";
constexpr char kMask[] = "mask";
constexpr char kIndex[] = "index";
constexpr char kChannels[] = "channels";
constexpr char kDcas[] = "dcas";
constexpr char kMain[] = "main";
constexpr char kPath[] = "path";
constexpr char kValue[] = "value";
constexpr char kRateMs[] = "rateMs";
constexpr char kScope[] = "scope";
constexpr char kN[] = "n";
constexpr char kLevels[] = "levels";
constexpr char kState[] = "state";
constexpr char kId[] = "id";
constexpr char kOp[] = "op";
} // namespace field

// ---------------------------------------------------------------------------
// Enumerated field values
// ---------------------------------------------------------------------------

namespace evfader_scope {
constexpr char kCh[] = "ch";
constexpr char kDca[] = "dca";
constexpr char kMain[] = "main";
} // namespace evfader_scope

namespace evconsole_state {
constexpr char kUp[] = "up";
constexpr char kDown[] = "down";
constexpr char kConnecting[] = "connecting";
} // namespace evconsole_state

// ---------------------------------------------------------------------------
// Declared ranges — the SENDER's range, i.e. what OpenMix may emit, NOT the
// console's domain. The bridge refuses anything outside one with
// `out_of_range` and never silently clamps it; clamping to the console's
// narrower domain is a separate step that happens bridge-side and is logged.
//
// Validate here too. A refusal costs a round trip; a mis-united value costs a
// live microphone.
// ---------------------------------------------------------------------------

struct Range {
    double min;
    double max;
    [[nodiscard]] constexpr bool contains(double v) const { return v >= min && v <= max; }
};

// unit: version · cite: constant:PROTO_MAJOR
// Major only. Minor is advisory and rides in `protoMinor`.
constexpr Range kRangeHelloProto{1.0, 255.0};

// unit: version · cite: constant:PROTO_MINOR
constexpr Range kRangeHelloProtoMinor{0.0, 255.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChFaderCh{1.0, 32.0};

// unit: dB · cite: constant:NEG_INF_DB
// <= MIN_DB means -inf. NOT the string "-inf".
constexpr Range kRangeChFaderLevelDb{-999.0, 10.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChMuteCh{1.0, 32.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChNameCh{1.0, 32.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChColorCh{1.0, 32.0};

// unit: index · cite: openmix:src/protocol/behringer/X32Protocol.cpp:384
// @987d579
// 16 slots, the palette OpenMix's core already hands drivers (X32
// /config/color). The bridge's PreSonus mapping is documented in
// docs/OMB_PROTOCOL.md.
constexpr Range kRangeChColorColorIndex{0.0, 15.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChGainCh{1.0, 32.0};

// unit: dB · cite: claims:line/chN/preampgain|ps.wire->ps.display
// THE ONE DELIBERATE EXCEPTION to sender-range. There is no X32 equivalent to
// cite: X32 splits a +/-18 trim from a patch-dependent head amp, which is why
// its driver reduces this to trim
// (openmix:src/protocol/behringer/X32Protocol.cpp:341-343 @987d579).
// setChannelPreamp(int, double gainDb) is absolute real dB and
// ActorProfile::gainDb is "preamp / head-amp gain", so 0..60 is the concept's
// own range and happens to equal the console's. Bridge logs every absolute it
// writes.
constexpr Range kRangeChGainGainDb{0.0, 60.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChHpfCh{1.0, 32.0};

// unit: Hz · cite: claims:line/chN/filter/hpf|ps.wire->ps.display
// WIDER than X32's 20..400 on purpose (D-004: support what the mixer
// supports). OPEN, logged as a claim row: the firmware table holds TWO hpf
// params, id 6 @0x51cf50 min 20 and id 0 @0x55d408 min 24 unit freq.0/off.
// DRIVER_SPEC's 24 and fwCurves.ts's 20 cite different rows of the same NAME —
// the keys-are-not-unique trap (data/README.md). 20 is used here because that
// is what the shipping converter uses; a 4 Hz floor difference is inaudible
// and the console clamps regardless.
constexpr Range kRangeChHpfFreqHz{20.0, 1000.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChPanCh{1.0, 32.0};

// unit: pan.norm · cite: openmix:src/core/Position.h:34-35 @987d579
// -1.0 hard left, 0.0 CENTRE, +1.0 hard right. The unit is named pan.norm
// rather than pan precisely because `pan` alone would not distinguish it from
// the +/-100 and 0..1 scales it sits between.
constexpr Range kRangeChPanPan{-1.0, 1.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChDelayCh{1.0, 32.0};

// unit: ms · cite: claims:line/chN/delay|ps.wire->ps.display
// SECOND deliberate exception to sender-range, same shape as ch.gain:
// Position::delay() is an unbounded double in milliseconds
// (openmix:src/core/Position.h:30-31 @987d579), so OpenMix declares no bound
// to inherit. The console's 0..85 ms is used instead — D-004, support what the
// mixer supports.
constexpr Range kRangeChDelayMs{0.0, 85.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChEqOnCh{1.0, 32.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChEqBandCh{1.0, 32.0};

// unit: index · cite: constant:EQ_BANDS
constexpr Range kRangeChEqBandBand{1.0, 4.0};

// kRangeChEqBandType IS DELIBERATELY ABSENT. PreSonus eq.eqtype{band} appears
// to clamp at 1, i.e. perhaps only two real values, and the index mapping is
// unverified (src/bridge/fatChannelBridge.ts:474-475). X32's own band-type
// enum is not established as the same set. SETTLED BY: Step eq.eqtype1 through
// 0..5 on a spare channel and read the shape off the surface at each stop.
// Until then the bridge passes the index through unmapped and this field stays
// optional with no declared range. No bound is emitted rather than an invented
// one — the bridge refuses what it cannot map, at runtime.

// unit: Hz · cite: claims:/ch/NN/eq/B/f|x32.wire->x32.real
constexpr Range kRangeChEqBandFreqHz{20.0, 20000.0};

// unit: dB · cite: claims:/ch/NN/eq/B/g|x32.wire->x32.real
// X32 and the console agree exactly on this one.
constexpr Range kRangeChEqBandGainDb{-15.0, 15.0};

// unit: Q · cite: claims:/ch/NN/eq/B/q|x32.wire->x32.real
// REAL Q, ascending. X32's wire is inverted and the console's is skewed; both
// inversions live below this boundary. Carrying real Q is what makes the eq-Q
// stage confusion (docs/CLAIMS.md) unrepresentable here.
constexpr Range kRangeChEqBandQ{0.3, 10.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeChDynCh{1.0, 32.0};

// unit: dB · cite: claims:/ch/NN/dyn/thr|x32.wire->x32.real
constexpr Range kRangeChDynThresholdDb{-60.0, 0.0};

// unit: ratio · cite: openmix:src/protocol/behringer/X32Protocol.cpp:83-84
// @987d579
// OpenMix's ratio universe is the 12-entry X32 list 1.1..100. The console's
// compressor ratio is 1..20 (claims:line/chN/comp/ratio) so everything above
// 20 clamps — logged bridge-side, same shape as releaseMs.
constexpr Range kRangeChDynRatio{1.0, 100.0};

// unit: ms · cite: claims:/ch/NN/dyn/attack|x32.wire->x32.real
// Console floor is 0.2 ms; 0 clamps up. Minor.
constexpr Range kRangeChDynAttackMs{0.0, 120.0};

// unit: ms · cite: claims:/ch/NN/dyn/release|x32.wire->x32.real
// Console tops out at 900 ms. A profile above that is unachievable — the
// bridge clamps and LOGS.
constexpr Range kRangeChDynReleaseMs{5.0, 4000.0};

// unit: dB · cite: claims:/ch/NN/dyn/mgain|x32.wire->x32.real
// OPTIONAL as of 1.2, and the bridge does NOT apply it. The sender range is
// solid; the PreSonus makeup domain has never been calibrated - the X32
// front-end maps it onto an ASSUMED 0..24 dB (fatChannelBridge.ts:303-310 says
// so outright). Makeup MOVES LEVEL, so a wrong one is audible on a live
// channel, unlike a wrong band type which is only a different shape. A driver
// with no verified target should omit it rather than have the bridge silently
// ignore a value the client believes landed; a client that sends it anyway
// gets a logged warning, not silence. Everything else in the block applies
// independently, which is why this is dropped rather than the whole op
// refused.
constexpr Range kRangeChDynMakeupDb{0.0, 24.0};

// unit: index · cite: constant:DCA_GROUPS
constexpr Range kRangeDcaFaderDca{1.0, 24.0};

// unit: dB · cite: constant:NEG_INF_DB
// Whether filtergroup volume follows the same firmware fader law as channel
// volume is assumed, not measured — a bridge-side accuracy question
// (DRIVER_SPEC §9 desk item 1), not a protocol one. The field is dB either
// way.
constexpr Range kRangeDcaFaderLevelDb{-999.0, 10.0};

// unit: index · cite: constant:DCA_GROUPS
constexpr Range kRangeDcaMuteDca{1.0, 24.0};

// unit: index · cite: constant:DCA_GROUPS
constexpr Range kRangeDcaNameDca{1.0, 24.0};

// unit: index · cite: constant:INPUT_CHANNELS
constexpr Range kRangeDcaMaskCh{1.0, 32.0};

// unit: bitmask · cite: constant:DCA_GROUPS
// Bit d-1 set means member of DCA d. 24 bits, so 0xFFFFFF. Must be a JSON
// number, never a string — the X32 `/` path wraps bitmasks as typed args and a
// Number() on the wrapper yields NaN, which reads as mask 0 and CLEARS every
// membership each cue (CLAUDE.md #43/#44). NDJSON has no such wrapper; this
// note exists so nobody adds one.
constexpr Range kRangeDcaMaskMask{0.0, 16777215.0};

// unit: dB · cite: constant:NEG_INF_DB
constexpr Range kRangeMainFaderLevelDb{-999.0, 10.0};

// kRangeSceneRecallIndex IS DELIBERATELY ABSENT. PreSonus projects/scenes are
// a different model from X32 scene numbers and the console's scene count is
// not established. DRIVER_SPEC §2 leaves caps.scenes unfilled for the same
// reason. SETTLED BY: Read the console's project/scene list and fix the count,
// then declare the range and set caps.scenes to match. No bound is emitted
// rather than an invented one — the bridge refuses what it cannot map, at
// runtime.

// unit: ms · cite: constant:METER_DEFAULT_RATE_MS
// Bounds are protocol-owned sanity limits: below 20 ms the bridge would outrun
// the console's own meter cadence, above 1000 ms the display is useless.
constexpr Range kRangeMetersSubRateMs{20.0, 1000.0};

// unit: index · cite: constant:INPUT_CHANNELS
// 1-based within its scope. 0 when scope is "main", which has no index.
constexpr Range kRangeEvFaderN{0.0, 32.0};

// unit: dB · cite: constant:NEG_INF_DB
constexpr Range kRangeEvFaderLevelDb{-999.0, 10.0};

} // namespace omb
