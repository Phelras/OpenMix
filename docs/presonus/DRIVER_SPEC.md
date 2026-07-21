<!-- Moved from the shim repo 2026-07-21 (D-007: three projects, no intermingling).
     Namespaced under docs/presonus/ so our files never collide with upstream's
     tree - keeps rebases clean. -->

# OpenMix StudioLive driver — implementation spec (Option C)

**Date:** 2026-07-20. Companion to `docs/OPENMIX_DRIVER_EVAL_2026-07-20.md` (read the
memo first; this spec assumes its recommendation: **thin native OpenMix driver
fronting the existing TS bridge over a protocol we own**, with a designed-in upgrade
path to a native UCNET backend later).

OpenMix citations are against commit `987d579` (v1.0.7). PreSonus facts cite this
repo's docs — they are **reused, not re-derived**; anything unverified is tagged
`[VERIFY]` with the experiment that settles it.

> **Verification pass 2026-07-21** against the local fork (`../OpenMix`, pinned at
> `987d579`). Citations checked: `MixerProtocol.h` surface, capabilities/factory/UI
> touch points, `dcaCount` dynamism, `LevelDb` dB contract, transport patterns,
> threading, show-file migration. **Three defects found and corrected in place:**
> (1) `readChannelDcaMask` returns `std::optional<quint32>`, not `quint32` — §3;
> (2) `setChannelColor` takes a palette **index**, not hex — §4.1;
> (3) declaring a new `ProtocolType` silently disables DCA sync — §2, now a
> required fork touch point (task 4b). The §11 doc contradictions it logged were
> all real and have been fixed in the source docs.

**Scope of v1:** everything OpenMix's core actually calls, at 24 DCAs — connection,
fader/mute (channel, DCA, main), DCA membership + names, channel names/colors, Fat
Channel setters, refresh/snapshot, fader feedback, metering, scene recall. Explicitly
out of v1: discovery (bridge address is configured, console address comes from the
bridge's existing `PRESONUS_HOST`), gate (OpenMix never sends it —
`docs/X32_OSC_GATE_DYN_EQ_RESEARCH.md` §1), pan (not in the `MixerProtocol` setter
surface), snippets (no PreSonus equivalent, #17).

---

## 1. Architecture

```
OpenMix (our fork, + PresonusBridgeProtocol driver)     C++ / Qt 6
      | OMB protocol: NDJSON over TCP, localhost:10099, versioned
      v
TheatricalPresonus bridge  (this repo)                  TypeScript
  ├─ x32/interface.ts      — X32 shim, UNCHANGED, still serves TheatreMix (udp/10023)
  ├─ bridge/omServer.ts    — NEW: OMB protocol server (tcp/10099)
  └─ presonus/*            — the one true PreSonus implementation (shared by both fronts)
      | featherbear presonus-studiolive-api (TCP 53000 + UDP metering)
      v
StudioLive 32SX
```

Both front-ends share the same PreSonus modules (`rawParam.ts`, `curves.ts`,
`fwCurves.ts`, the schema, the mock console). The C++ driver contains **no PreSonus
knowledge**: no curves, no key names, no endianness, no UBJSON. It speaks real units
(dB/Hz/ms) both directions, mirroring the `MixerProtocol` contract
(`src/core/LevelDb.h:5-8`).

**Upgrade path to Option B:** the driver's public face (`MixerProtocol` overrides,
capabilities entry, factory/UI registration) is identical for B; only the private
transport/session layer changes (OMB client → UCNET stack). Structure the driver as
`PresonusProtocol` (the `MixerProtocol` subclass) delegating to a `Session` interface
with one v1 implementation, `BridgeSession`.

---

## 2. OpenMix-side registration (the fork's full footprint)

| Touch point | Change |
|---|---|
| `src/protocol/MixerCapabilities.h:9-43` | add `ConsoleType::StudioLive32SX`; add `Manufacturer::PreSonus` (h:55) |
| `src/protocol/MixerCapabilities.cpp:5-529` | caps entry — see below |
| `MixerCapabilities.cpp:531-608, 610-648, 660-715, 717-732` | `forProtocolId("studiolive-32sx")`, `allSupported()`, `isSupported()`, `manufacturerName()` |
| `src/protocol/ProtocolFactory.cpp:31-89, 96-129` | factory case + `isImplemented` |
| `src/ui/ConnectionPanel.cpp:41-43` | **CORRECTED 2026-07-21 — this was wrong.** PreSonus does NOT appear automatically. `populateProtocolCombo()` iterates a hard-coded `const Manufacturer order[]` array; a manufacturer absent from it is silently omitted from the combo no matter what `forManufacturer` returns. `Manufacturer::PreSonus` must be appended to that array. Verified by reading the function, not by assuming. |
| **`src/ui/DCAMappingPanel.cpp:725`** | **REQUIRED — see the trap below.** Re-gate "Sync from Mixer" on a capability, not on `ProtocolType` |
| `CMakeLists.txt` SOURCES | `src/protocol/presonus/PresonusProtocol.{h,cpp}`, `BridgeSession.{h,cpp}` |
| `tests/CMakeLists.txt` | `test_presonus_protocol` |

### The `ProtocolType` trap (found 2026-07-21 — would have silently disabled DCA sync)

Adding `ProtocolType::BridgeTcp` looks free. It is not. `DCAMappingPanel.cpp:725`
gates "Sync from Mixer" — reading the console's live DCA layout into OpenMix — on:

```cpp
// only OSC (X32/M32/WING) & loopback support DCA queries
if (caps.protocol != ProtocolType::OscUdp && caps.protocol != ProtocolType::Internal) {
    QMessageBox::information(..., tr("DCA assignment sync is not supported for %1.")...);
    return;
}
```

A new protocol type therefore **disables DCA sync on the very console the driver
exists to serve**, and it fails as a polite dialog rather than an error — the
silent-degradation shape this project keeps getting caught by.

**Decision (AJ, 2026-07-21): add `BridgeTcp` honestly and patch the gate.**
Replace the protocol check with a capability — add `bool supportsDcaSync = true`
to `MixerCapabilities` (defaulting true preserves current behavior for every
existing console), or reuse `supportsParameterFeedback()`. This is a small,
self-contained, genuinely upstreamable change and makes a good first PR to
gauge the maintainer's appetite before proposing a whole driver (memo §2.7).

Two further notes on that code path, both verified:

- The sync loop builds **raw zero-padded OSC strings** (`/ch/%1/grp/dca`,
  `useZeroPadding = caps.type != ConsoleType::Wing`) and dispatches via
  `requestParameterAsync` — it does **not** call `readChannelDcaMask`. So even
  past the gate, our driver's raw-path escape hatch must recognize
  `/ch/NN/grp/dca` and `/bus/NN/grp/dca` and answer them from cache or via OMB
  `state.get`. Handle this in `requestParameterAsync`, and cover it in
  `test_presonus_protocol`. (Making that loop use the semantic
  `readChannelDcaMask` accessor is a larger upstream cleanup — out of scope.)
- **24 DCAs work through sync once past the gate**: the populate loop is
  `for d in 1..caps.dcaCount` with `mask & (1 << (d-1))`, which is correct to
  bit 23.

Capabilities entry (values from this repo's ground truth):

```cpp
case ConsoleType::StudioLive32SX:
    caps.manufacturer   = Manufacturer::PreSonus;
    caps.protocol       = ProtocolType::/* new: BridgeTcp */;
    caps.displayName    = "PreSonus StudioLive 32SX (bridge)";
    caps.protocolId     = "studiolive-32sx";
    caps.defaultPort    = 10099;               // the bridge's OMB port, not the console
    caps.dcaCount       = 24;                  // filtergroup.ch1..24 — `shim:docs/PROTOCOL.md` part 2 §2
    caps.inputChannels  = 32;
    caps.mixBuses       = 16;                  // FlexMixes
    caps.scenes         = /* project/scene model differs; see §8 scene mapping */;
```

`dcaCount = 24` is consumed dynamically by the whole core (memo §2.3 — cue grid clamp
64 at `CueTableModel.cpp:49-55`, DM7/SD7 precedent at `MixerCapabilities.cpp:408,430`).
Known cosmetic gap: digit-key DCA navigation covers 1–9 only (`DcaGridNav.h:30-38`);
arrow keys reach 10–24. Optional upstream-able fix, not v1.

---

## 3. Driver class skeleton (against the real base-class surface)

Signatures from `src/protocol/MixerProtocol.h:20-125`; semantic-setter defaults are
no-ops (`MixerProtocol.cpp:13-34`), and the `setDca*` defaults emit X32-flavored
`/dca/N/...` paths (`MixerProtocol.cpp:23-31`) — **override all three** so nothing
falls through to a foreign path shape.

```cpp
// src/protocol/presonus/PresonusProtocol.h
class PresonusProtocol : public MixerProtocol {
    Q_OBJECT
  public:
    explicit PresonusProtocol(const MixerCapabilities& caps, QObject* parent = nullptr);

    // ---- pure virtuals (MixerProtocol.h:27-42, 95-96) ----
    QString protocolName() const override;            // "PreSonus StudioLive (bridge)"
    QString protocolDescription() const override;
    bool connect(const QString& host, int port) override;   // host:port = the BRIDGE
    void disconnect() override;
    bool isConnected() const override;
    QString connectionStatus() const override;
    ConnectionState connectionState() const override;
    void sendParameter(const QString& path, const QVariant& value) override; // OMB raw op (escape hatch)
    QVariant getParameter(const QString& path) override;                     // cache
    void requestParameter(const QString& path) override;
    void requestParameterAsync(const QString& path, ParameterCallback cb) override;
    void recallSnapshot(const Cue& cue) override;
    void recallScene(int sceneNumber) override;
    void refresh() override;                          // OMB state.snapshot
    int latencyMs() const override;

    // ---- semantic setters (MixerProtocol.h:53-72) — all real units ----
    void setChannelFaderDb(int ch, double dB) override;
    void setChannelMute(int ch, bool muted) override;
    void setChannelPreamp(int ch, double gainDb) override;
    void setChannelHpf(int ch, bool on, double freqHz) override;
    void setChannelEqOn(int ch, bool on) override;
    // transcribed verbatim from MixerProtocol.h:58-66 on 2026-07-21 — no longer "open the header"
    void setChannelEqBand(int channel, int band, bool on, int type, double freqHz,
                          double gainDb, double q) override;
    void setChannelDynamics(int channel, bool on, double thresholdDb, double ratio,
                            double attackMs, double releaseMs, double makeupDb) override;
    void setChannelName(int ch, const QString& name) override;
    void setChannelColor(int channel, int color) override;   // palette INDEX, not hex — see §4.1
    void setDcaMute(int dca, bool muted) override;
    void setDcaFaderDb(int dca, double dB) override;
    void setDcaName(int dca, const QString& name) override;
    void setChannelDcaMask(int ch, quint32 mask) override;      // h:75-82
    // CORRECTED 2026-07-21: the real signature is std::optional<quint32> and is
    // [[nodiscard]]; `quint32` does not compile as an override. Same for the bus
    // variant. Return nullopt when the mask is not yet known — the caller
    // distinguishes "unknown" from "member of nothing", and collapsing them
    // reads as "clear every membership".
    [[nodiscard]] std::optional<quint32> readChannelDcaMask(int ch) override;
    [[nodiscard]] std::optional<quint32> readBusDcaMask(int bus) override;

    const MixerCapabilities& capabilities() const override;
    bool supportsParameterFeedback() const override { return true; }  // h:102

  private:
    BridgeSession m_session;      // owns the QTcpSocket, by value (transport pattern:
                                  // X32Protocol.h:125 / TcpTransport.h:49)
    MixerCapabilities m_caps;
    QHash<QString, QVariant> m_cache;
    QTimer m_pingTimer;           // OMB liveness, §5
};
```

~~Copy the exact parameter lists ... at implementation time.~~ **Done 2026-07-21** —
the lists above are transcribed from `MixerProtocol.h:52-73` against `987d579` and
match the no-op definitions in `MixerProtocol.cpp:13-21`. Threading: none — OpenMix drivers run on the main event loop
(memo §2.1); `BridgeSession` uses `QTcpSocket` signals and `QTimer`s only, mirroring
`TcpTransport` (`src/protocol/transport/TcpTransport.h`, which already implements
reconnect/backoff and can be reused outright).

---

## 4. The OMB protocol (OpenMix↔Bridge) — SEE THE SCHEMA

> **Rewritten 2026-07-21. This section used to restate 21 ops and their field
> shapes. It no longer does, because that made it a second copy of the contract —
> and the copies had already diverged (this spec said `db`; the schema says
> `levelDb`). `shim:docs/LESSONS.md` §10: two copies of one source is a bug.**

**The protocol is defined by `shim:data/omb_schema.json` and nothing else.**

| what | where |
|---|---|
| ops, fields, units, ranges, error codes | `shim:data/omb_schema.json` — **authoritative** |
| the C++ constants and types | `src/protocol/presonus/omb_protocol.generated.h` — **vendored, do not edit** |
| framing, lifecycle, worked examples | `shim:docs/OMB_PROTOCOL.md` |
| the generator | `shim:scripts/gen-omb.mjs` (`--check` verifies the vendored output is current) |

The header in this repo is a **vendored copy**, so the fork builds standalone
from a fresh clone with no path dependency on the shim (D-007). When the schema
changes: regenerate in the shim, copy the header here, commit both sides. Drift
is caught at runtime by the `hello` frame's version check, and at build time by
`gen-omb.mjs --check`.

### What the driver may assume

- **Every numeric field declares a unit in the schema.** The generator refuses a
  schema where one does not. That refusal is the whole reason this boundary
  exists: it is what makes the real-units-vs-wire-value ambiguity — the one that
  put 60 dB of preamp on four live mics through the shim — unrepresentable here.
- **−inf is `NEG_INF_DB` (−999.0), not a string.** Upstream already defines that
  sentinel (`src/core/LevelDb.h`), so the driver passes it through untranslated.
- **No PreSonus knowledge crosses into this repo.** Curves, key names,
  endianness, the `diggainactive` source switch, the gain baseline arithmetic —
  all bridge-side. If you find yourself needing a PreSonus fact to write C++
  here, that is a design error, not a lookup.

### Scale traps, because the address does not tell you the scale

`PlaybackEngine` emits some values through the **raw** path, so the driver sees
an X32-shaped address carrying an OpenMix-scaled value:

| value | OpenMix core scale | note |
|---|---|---|
| pan | **−1.0 .. +1.0**, centre `0.0` (`src/core/Position.h:34`) | *Not* the X32 ±100 the shim converts. Reusing the shim's formula maps hard-left to ≈centre — silent, and looks almost right. `shim:docs/DECISIONS.md` D-012. |
| delay | seconds, and **only sent when > 0** (`src/core/PlaybackEngine.cpp:580`) | "no delay" is silence, not zero. |
| levels | dB everywhere (`src/core/LevelDb.h:5-8`) | the contract that motivates the driver. |

## 5. Connection lifecycle, liveness, reconnect

1. **Connect:** driver opens TCP to `host:port` from the OpenMix connect dialog
   (the bridge's address, normally `127.0.0.1:10099`) → `hello` exchange →
   `state.snapshot` → `meters.sub` → `ConnectionState::Connected` **only if**
   `ev.console` says the console link is up; otherwise report
   "bridge up, console down" via `connectionStatusChanged` and stay `Connecting`.
   Never report Connected off a proxy signal — the 2026-07-14 postmortem lesson
   ("the bridge logged its own success") applies verbatim.
2. **Liveness (both directions, symmetric by design — unlike X32's one-directional
   24 s rule that burned us):** driver pings every 2 s; either side treats 6 s of
   total silence as link-dead. Meter/fader events count as traffic.
3. **Reconnect:** reuse OpenMix's `TcpTransport` backoff behavior
   (`TcpTransport.h:53-60`) or mirror it: exponential backoff capped 30 s,
   `connectionLost` signal on drop, auto-resubscribe (`snapshot` + `meters.sub`) on
   re-establish. Bridge side: featherbear reconnect to the console stays the bridge's
   job (#26) and is reported through `ev.console`.
4. **Discovery:** none in v1 (bridge address is user-entered; console address is the
   bridge's `PRESONUS_HOST`). If ever wanted: the discovery framework supports raw
   UDP probes + TCP identify (`OscProbeStrategy.h:15-26`), which fits UCNET's shape —
   deferred until Option B.
5. **Shutdown ordering:** OpenMix deletes the driver on disconnect
   (`Application.cpp:428-437`) — `BridgeSession` must close cleanly in its destructor;
   the bridge tolerates client disappearance without touching console state.

---

## 6. Metering path and calibration

- Source: `client.meterSubscribe()` + `"meter"` events, MeterGroup 0 = input signal
  (`meterBridge.ts:63-66`), values u16, **full scale 65535** (retraction d61821e —
  corroborated: library parses `levl` as `readUInt16LE`; do not resurrect 2048/32767).
- Bridge normalizes `raw/65535 → 0..1` and emits `ev.meters` at 100 ms (OpenMix's UI
  need is scribble-strip/monitoring, not sample-accurate; X32 native is 50 ms —
  bump later if the UI feels sluggish).
- Driver emits `channelMeter(ch, level)` (`MixerProtocol.h:104-124`); core
  `ChannelMonitor` consumes it (`Application.cpp:345`) — dead-mic detection on the
  OpenMix side comes for free once levels are honest.
- `[VERIFY]` **slot mapping:** MeterGroup 0 returned 21 values against 32 channels
  (`meterBridge.ts:29-33`); index→channel identity is assumed 1:1 and unverified
  per-slot. Calibration: signal on one known channel at a time
  (`scripts/identify-meter-slot.mjs` exists). Same open item as shim #18/#19 — one
  fix serves both fronts.
- `[VERIFY]` **full-scale ground truth:** onboard signal generator at 0 dBFS, read the
  peak (procedure in `meterBridge.ts:79-83`). Display-only; cannot affect control.

---

## 7. Build, packaging, install (theater Mac)

1. **Fork:** `git.avezzano.io/the_og/OpenMix` mirror of upstream; branch
   `presonus-driver` off the `v1.0.7` tag. Rebase per upstream release (memo §7).
2. **Toolchain:** Qt 6.11 pinned via `aqtinstall` (matches upstream CI,
   `.github/workflows/build.yml:38-42`), CMake ≥3.16, Xcode CLT. One
   `scripts/build-openmix.sh` in this repo: configure, build, bundle `OpenMix.app`,
   zip with the commit hash in the name.
3. **Deps note:** liblo and RtMidi are handled by upstream's build (RtMidi vendored);
   nothing new — the driver adds no third-party dependency (QTcpSocket + QJsonDocument
   only). That is a deliberate spec constraint: keep the fork trivially buildable.
4. **Install:** keep the last known-good `OpenMix.app` zip beside the show kit;
   the bridge runs as today (`npm start`, `.env` with `PRESONUS_HOST` — the fresh-clone
   trap in CLAUDE.md §gotchas still applies, and #47's env-loading fix should land
   with the OMB server so the failure mode dies).
5. **Runtime config:** bridge gains `OMB_PORT` (default 10099) and starts the OMB
   server alongside the X32 shim in `index.ts`; a flag (`OMB_DISABLE`, `X32_DISABLE`)
   allows running either front alone.

---

## 8. Migration from the shim, and coexistence

- **Show files migrate by construction** (memo §2.4): open the X32-programmed show,
  switch the console type to "PreSonus StudioLive 32SX (bridge)" in the connection
  panel (`ConnectionPanel.cpp:418-426` persists it), reconnect. Levels are dB in the
  file (v1.0.7+), DCA maps are int-keyed. Verify any cue that used raw
  `Cue::parameters()` OSC paths — those do not transfer (sent verbatim,
  `X32Protocol.cpp:299-307`); expected count at this venue: zero.
- **Scene indices:** X32 `goscene` indices and PreSonus project/scene names are
  different models; the bridge's index→(project,scene) map (#15) is shared by both
  fronts, so a show migrated from the shim keeps its scene numbers.
- **Coexistence during a run:** the bridge serves the X32 shim (TheatreMix, udp/10023)
  and OMB (OpenMix, tcp/10099) simultaneously — same process, same featherbear client,
  same state. Technically safe: both fronts already funnel through one client today.
  **Operationally, one cue system drives a show** (memo risk #11): the bridge logs an
  explicit warning when both an X32 client and an OMB client are issuing SETs in the
  same 10 s window.
- **Rollback:** the shim is untouched by this work (the OMB server is additive), so
  rollback = close OpenMix-fork, open TheatreMix or stock OpenMix against the shim.
  Keep the `show-safe-*` tag runnable at all times.

---

## 9. Test strategy

**Unit, off-console (CI-able):**
- TS: OMB server framing/versioning/liveness tests; conversion goldens (dB↔wire per
  param) — mostly *already exist* as `curves.test.ts` / `fwCurves.test.ts` /
  `realUnits.test.ts`; add table-inverse round-trip tests for the snapshot path.
- TS: full-stack against the mock console (e4c9836), which deliberately reproduces
  the discrete-echo behavior — this is where the own-write suppression (§4.2) gets a
  regression test that fails without suppression.
- C++: `test_presonus_protocol` (Qt Test, offscreen, like the other 45): fake OMB
  server on a `QTcpServer` fixture; assert every semantic setter emits the right
  frame, `refresh()` populates the cache, `channelFaderChanged` fires on `ev.fader`,
  version mismatch refuses, 6 s silence → `connectionLost`.
- **Golden vectors, shared:** one JSON file generated by the TS side (op frame →
  expected bytes-on-console for a sample of params, plus dB↔wire tables at the
  printed fader marks). The C++ tests replay the frames; the TS tests assert the
  console bytes. When Option B arrives, the same file becomes the contract that makes
  the C++ UCNET re-implementation checkable against everything this repo proved —
  that file is B's insurance policy and should be built now, while the facts are warm.
- Positive controls, per `shim:docs/LESSONS.md` §5b: every new probe/test must
  demonstrate it *can* fail (feed it a known-wrong value first). Test values must
  discriminate (never probe a curve at its fixed point — the eq-Q 0.5 lesson).

**Real 32SX (one dark-stage session, ~2 h):**
1. `[VERIFY]` DCA/aux volume fader law (§4.1 `dca.fader`/`main.fader`): write dB via
   table, read the surface at 0 / −6 / −27.6.
2. `[VERIFY]` main-mute PV format (#46 — shared with the memo's gate list).
3. `[VERIFY]` `diggainactive`/trim ears test (shared with gate list item 1).
4. Meter slot identification + 0 dBFS full-scale (§6).
5. DCA 9–24: assign on the console, confirm OpenMix's grid shows and drives them;
   assign from OpenMix, confirm the surface follows. This is the 24-DCA acceptance
   test.
6. Fader dB accuracy: park OpenMix faders at printed marks via cues, read the surface.

**Dark stage, full-rig (before any show use):**
- The `shim:docs/LESSONS.md` show file, rebuilt in OpenMix: 8 cues, DCA moves,
  offsets, profiles-equivalent (Fat Channel cues), meters live.
- Kill-drill: SIGKILL the bridge mid-cue → console freezes at last state (verify),
  OpenMix reports lost, bridge restart → auto-reconnect → next cue fires.
- Soak: 2 h idle with meters streaming, zero disconnects (the 30 s soak of Phase 1 is
  not enough — `shim:docs/PROTOCOL.md` part 1 §"deliberately not verified").

---

## 10. Task list (ordered, sized) → Gitea

Sizes: S ≤ ½ day · M = 1–2 days · L = 3+ days. New milestone: **"Phase 8: OpenMix
native path (Option C)"**. The pre-pivot gate items go under the existing Phase 6/7
milestones since they are shim-verification work.

| # | Task | Size | Milestone / issues |
|---|---|---|---|
| 0 | **Gate list** (memo §1.3): diggainactive ears test · main-mute desk test (#46) · one real TheatreMix level offset · tag `show-safe` | M (one desk session) | Phase 7; #46 + 2 new issues |
| 1 | Upstream email/issue: "would you take a StudioLive Series III driver?" | S | new issue, `research` |
| 2 | OMB protocol doc (`docs/OMB_PROTOCOL.md`, schema + constants generator) | S–M | Phase 8 |
| 3 | `bridge/omServer.ts`: framing, hello/version, liveness, `ch.fader`/`ch.mute`/`state.snapshot` against the mock console | M | Phase 8 |
| 4 | OpenMix fork scaffolding: enum, caps (24 DCAs), factory, UI, CMake, empty driver that connects + hello | M | Phase 8 |
| 4b | **Patch `DCAMappingPanel.cpp:725`** — re-gate DCA sync on a capability flag, not `ProtocolType` (§2 trap). Ship as a standalone upstream PR first; it stands on its own merit and tests the maintainer's responsiveness | S | Phase 8; pairs with task 1 |
| 5 | Driver fader/mute/name/color + cache + `refresh()`; C++ test fixture | M | Phase 8 |
| 6 | DCA: `dca.mask` (shadow diff ported from `dcaBridge.ts`), `dca.fader/mute/name`; 24-DCA UI check against mock | M | Phase 8; supersedes the OpenMix half of #21/#22/#24 |
| 7 | Feedback push: `ev.fader` from MS frames, `ev.param` with own-echo suppression + its failing-without-suppression test | M | Phase 8; shares design with #48 |
| 8 | Meters: `ev.meters` → `channelMeter`; slot-ID + full-scale calibration script reuse | S–M | Phase 8; #18/#19 shared |
| 9 | Fat Channel ops (`ch.trim/hpf/eq.*/dyn`) — bridge side is conversion reuse, driver side is setter plumbing | M | Phase 8; #34 shared |
| 10 | Scene recall + index map | S | Phase 8; #15/#16 shared |
| 11 | Mac build script, pinned Qt, packaged .app; `OMB_PORT`/disable flags; #47 env fix | S–M | Phase 8 |
| 12 | Golden-vector corpus (TS-generated, C++-consumed) | S–M | Phase 8 — **B's insurance; do not skip** |
| 13 | Dark-stage session A (verification list §9) | M | Phase 7 |
| 14 | Dark-stage session B (full-rig drill + soak) | M | Phase 7 |
| 15 | *(conditional)* Option B: `UcnetSession` behind the same driver face — UBJSON/zlib/CK reader in C++ against the golden corpus, UCNET discovery probe, native KA | L (multi-week + desk time) | future milestone "Phase 9: native UCNET", gated on #1's answer and a hardware budget |

Critical path: 0 → 2 → 3 → 4 → 5 → 6 → 13. Items 7–10 parallelize after 5.
Realistic calendar for a working OpenMix-drives-a-rehearsal build (through task 13):
**~2 weeks of focused evenings**, dominated by the two console sessions, not by code.

---

## 11. Contradictions found while writing this spec

**All four were confirmed real and fixed in the source docs on 2026-07-20**
(clean rewrites; `CLAUDE.md` gained a doc-freshness rule naming this failure).
Retained here as the record of what was wrong:

- the shim's Gitea issues "Status" section is stale (router.ts is not Phase-1 stubs; Phase 2
  is substantially wired). Update or delete the section.
- `shim:docs/PROTOCOL.md` part 1 keepalive (8000 ms) and connect handshake
  (`/xinfo`-only) are wrong against OpenMix v1.0.7 (4500 ms; `/info`+`/xinfo`,
  `X32Protocol.h:135`, `X32Protocol.cpp:227-232`). Shim-impacting either way — fix
  regardless of this project.
- `docs/ARCHITECTURE.md` "Still open: grp/dca SET is not bridged" is stale
  (implemented, `dcaBridge.ts:195-225`).
- `shim:docs/PROTOCOL.md` part 1 §"The DCA mismatch" still says PreSonus "has no equivalent
  first-class abstraction" — superseded by the Filter DCA Group findings it predates
  (`ARCHITECTURE.md` §"The DCA problem — SOLVED"). Update the stale paragraph.
