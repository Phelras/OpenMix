<!-- Moved from the shim repo 2026-07-21. Supporting analysis for the decision
     recorded as D-001 in the shim's docs/DECISIONS.md. -->

# OpenMix native-driver evaluation — decision memo

**Date:** 2026-07-20.
**Question:** keep driving OpenMix through the X32 emulation shim (A), write a native
OpenMix driver speaking UCNET directly (B), or write a thin native OpenMix driver that
fronts the existing TS bridge over a protocol we own (C).
**Evidence base:** this repo's docs/captures/commits, and the OpenMix source read at
HEAD `987d579` (v1.0.7, 2026-07-18) — every OpenMix claim below carries a `file:line`
against that commit. Where this memo contradicts an older doc in this repo, the memo is
reporting the code and the doc is stale; each case is called out.

---

## 0. Bottom line up front

**Build the driver — as Option C first, with B as the explicit end-state.** Sequencing:

1. **Before the pivot, land the 4-item gate list in §1.3** (one console session, ~half a
   day at the desk). Two of the items are open safety questions where the operator's
   console can disagree with the software's belief; freezing the shim without settling
   them ships a known unknown into a live run.
2. **Pivot to Option C**: a small C++ `MixerProtocol` subclass in the OpenMix tree that
   speaks a versioned protocol of our own design to the existing TS bridge. The C++
   side contains **zero PreSonus knowledge** — every curve, endianness rule, and key
   name stays in the TypeScript where it is already hardware-verified and tested.
   Est. 400–800 lines of C++ plus a bridge-server module in TS.
3. **Option B is C's second phase, not its rival.** C builds every piece of B that
   touches the OpenMix core (ConsoleType, capabilities, factory, UI, discovery,
   tests); B later replaces only the backend of the driver (bridge-RPC → native
   UCNET). Do B if and when (a) upstream signals it would merge a PreSonus driver, or
   (b) the two-process show path measurably fails. Neither is true today.

**Two loud findings that pressure-test the framing — read these even if you skip the rest:**

- **§1.1: the pivot-now premise is partly stale.** Three of the four regressions the
  pivot brief lists (level offsets ack-only, `grp/dca` SET unbridged, `/ch/NN/mix/on`
  typed-arg, router.ts "Phase-1 stubs") are already fixed in code. The *real* open
  safety items are different ones (§1.2), and they are smaller — the gate list is
  short, not a phase.
- **§3: the emulation tax is real, but the majority of it was paid on the TheatreMix
  path, which no OpenMix driver touches.** TheatreMix stays on the X32 shim under every
  option. If TheatreMix remains the show driver, the shim remains show-critical
  regardless — the driver deletes the tax only for the OpenMix half of the future.
  This does not argue against building the driver (AJ's starting hypothesis survives);
  it argues hard about *sequencing and expectations*, and it is why C (which keeps one
  PreSonus implementation serving both clients) beats B (which forks the PreSonus
  knowledge into a second language) for a one-person team.

---

## 1. What the pivot freezes — safety audit of the current run

### 1.1 The brief's list, checked against the code (the code wins)

| Claimed regression | Actual state |
|---|---|
| "Level offsets are acked-but-not-applied" | **Stale — wired 2026-07-16** (c30903f). The slash path converts real dB through the firmware's 5-point fader table (`src/x32/realUnits.ts:150`), and both segments the offsets touch were read back off the console (wire 0.2470703125 → −27.6 dB, wire 0.576 → −6.0 dB). ⚠️ Residual: **never exercised via a real TheatreMix offset** — the wire values are confirmed, the end-to-end feature is not (`shim:docs/LESSONS.md` row 2). |
| "`grp/dca` SET is unbridged and warns" | **Stale — implemented** (`src/bridge/dcaBridge.ts:195-225`), diffed against a write-through shadow, and live-verified at the Majestic 2026-07-15 (the accumulation bug was found by the operator and fixed, aaa68ae + root cause 734d609). `ARCHITECTURE.md`'s "Still open" line predates this. |
| "`/ch/NN/mix/on` latent typed-arg case still open" | **Stale — fixed.** `router.ts:133` uses `onArgToInt`, which unwraps the `{type:"i",value}` envelope; both slash and direct shapes are accepted. |
| "router.ts is still Phase-1 stub routes; Fat Channel discovery unwired" | **Stale — the shim's Gitea issues is out of date.** `router.ts` has real fader/mute/name/main routes; `fatChannelBridge.ts` registers ~832 Fat Channel handlers with hardware-confirmed conversions (probe-semantics: eq gain/freq/thr/Q all exact on the console; comp attack/release confirmed 2026-07-16, d522384). |

### 1.2 The regressions that are actually open

These are the items where a pivot freezes a state in which **the operator's console can
disagree with what the software believes**, ordered by severity:

1. **`digitalgain` may be inert when `diggainactive = 0`** (f02b163). Trim/profile
   gain writes target `digitalgain` (`fatChannelBridge.ts:371`), the dump shows
   `line/ch1/diggainactive = 0` while `digitalgain = 0.625` (+5 dB), and if the flag
   gates the gain, **every trim write stores, round-trips, reads back correct, and does
   nothing to the audio**. TheatreMix would believe a profile's gain landed; the mic
   would be at the old gain. UNKNOWN — settled only by signal through the channel, a
   +10 dB trim, and ears (the closing note of f02b163). This is precisely the "console
   disagrees with software belief" class, and it is the top gate item.
2. **Main-mute write format unverified** (#46). `/main/st/mix/on` writes raw
   `PV aux/ch1/mute` + `aux/ch2/mute` (`router.ts:301-319`); no capture has ever shown
   a PV *mute* write to an aux, so the byte layout is pattern-inferred, not observed.
   Failure mode: "mute the PA" does nothing, or half of it. One desk test settles it.
3. **Position presets (pan, delay) are acked-but-dropped** (#49). ~1,821 writes per
   session answered and discarded (real-unit guard, deliberately — pan's `0` means
   *centre* in real units and *hard left* as a wire value). TheatreMix believes
   positions apply; the console never moves. Not a silencing risk, but a
   show-doesn't-match-plot risk, and it is silent.
4. **Level offsets end-to-end** — wired but unexercised via a real TheatreMix offset
   (§1.1 row 1). The one address where being wrong silences an actor.

Known-and-accepted (pivot does not worsen them, listed for completeness): the
unsolicited-push gap (#48 — live editing / backup channels / cue markers cannot work,
and any future push implementation must suppress our own PreSonus echoes or it rebuilds
the #42 loop through a different door, `shim:docs/LESSONS.md` §"THE TRAP");
dead-mic detection untested (#18 — `RAW_FULL_SCALE` is now 65535 and wire-consistent
after the 2048 retraction, d61821e; whether TheatreMix's monitoring actually fires is
unknown); FX assignments/bus mutes (#50); scene recall (#16/#17); DCA colour (enum→hex
unmapped).

### 1.3 The gate list — finish these, then pivot

One dark-stage session covers all four:

1. **The ears test for `diggainactive`** — run `scripts/read-gain-chain.mjs`, put
   signal through a channel, write +10 dB of trim, listen. If inert, either write
   `diggainactive=1` alongside (after confirming it is user-settable) or retarget —
   and log the answer in `shim:docs/PROTOCOL.md` §2.4.
2. **Mute the mains from TheatreMix** (#46) — confirm both Subs drop, capture the PV
   frames, watch for link-state weirdness.
3. **One real level offset through TheatreMix** (`shim:docs/LESSONS.md` row 2) —
   set −6 dB on a cue, watch the fader land at −6.0 on the surface.
4. **Tag the shim** (`git tag show-safe-YYYY-MM-DD`) and freeze it as the version that
   runs shows during the driver build. The pivot stops shim *feature* work; it must
   not stop the shim being a known quantity.

Items 1–3 are the difference between "the shim is frozen in a verified state" and "the
shim is frozen with two open questions under live mics." Pan/delay (#49) stays
guarded-and-dropped — acceptable to freeze because it is documented, deliberate, and
fails toward "nothing happens," but it goes on the driver's feature list so it ships
correctly there.

---

## 2. What the OpenMix source actually says (the research findings)

All citations at commit `987d579` (v1.0.7).

### 2.1 Driver contract

- Base class `OpenMix::MixerProtocol : public QObject` —
  `src/protocol/MixerProtocol.h:20-125`. Pure virtuals: `protocolName`,
  `protocolDescription`, `connect(host,port)`, `disconnect`, `isConnected`,
  `connectionStatus`, `connectionState`, `sendParameter(path,QVariant)`,
  `getParameter`, `requestParameter`, `requestParameterAsync`, `recallSnapshot(Cue)`,
  `recallScene(int)`, `refresh`, `latencyMs`.
- Optional virtuals with no-op defaults (`MixerProtocol.cpp:13-34`): semantic setters
  `setChannelFaderDb/Mute/Preamp/Hpf/EqOn/EqBand/Dynamics`, `setChannelName/Color`,
  `setDcaMute/FaderDb/Name`, `setChannelDcaMask`/`readChannelDcaMask` (+bus variants),
  `readChannelFader`, `requestConsoleNames`, `capabilities()`,
  `supportsParameterFeedback()` (default false).
- **The contract is real-units end to end.** "Levels are dB everywhere: in cues,
  across the protocol API, and into each driver, which encodes dB the way its console
  wants" (`src/core/LevelDb.h:5-8`; sentinels `NEG_INF_DB=-999`, `MIN_DB=-95`,
  `MAX_DB=10`, h:12-18). The v1.0.7 release migrated cue storage to dB (`b96f135`).
  A native driver is handed **dB, Hz, ms** — the wire-value-vs-real-unit ambiguity
  that produced this repo's two safety incidents *cannot exist* at this boundary.
- Signals include `parameterChanged`, `channelFaderChanged(ch, dB)`,
  `channelMeter(ch, float 0..1)`, `connectionLost` (`MixerProtocol.h:104-124`).
- Threading: **none** — zero `QThread`/`moveToThread` hits in `src/`; drivers live on
  the main Qt event loop, use member `QTimer`s and socket signals. The driver owns its
  transport by value and the transport owns the socket
  (`X32Protocol.h:125` → `OscTransport.h:47 QUdpSocket m_socket;`
  `TcpTransport.h:49 QTcpSocket m_socket;` with built-in reconnect/backoff h:53-60).
- Lifecycle: constructed by `ProtocolFactory::create` with `Application` as parent
  (`Application.cpp:376,408`); deleted explicitly on disconnect
  (`Application.cpp:428-437`).

### 2.2 Registration — compiled in, no plugins

`grep QPluginLoader|Q_PLUGIN|QLibrary` over the tree: **zero hits**. A driver must be
compiled into the binary. Touch points for a new console: `ConsoleType` enum
(`MixerCapabilities.h:9-43`), the capabilities switch
(`MixerCapabilities.cpp:5-529`), `forProtocolId` (:531-608), `allSupported()`
(:610-648), `ProtocolFactory::create` (`ProtocolFactory.cpp:31-89`) and
`isImplemented` (:96-129), the CMake sources list, and the manufacturer list in
`ConnectionPanel` (`ConnectionPanel.cpp:46`, `MixerCapabilities.cpp:717-732`).
**Consequence: options B and C both mean carrying an OpenMix fork until (unless)
upstream merges.** There is no out-of-tree escape hatch.

### 2.3 DCA count — per-driver, core is genuinely dynamic. 24 is reachable.

- Declared per console in the capabilities table: X32 `dcaCount = 8`
  (`MixerCapabilities.cpp:16`); **Yamaha DM7 = 24 (:408) and DiGiCo SD7 = 24 (:430)
  already exist in-tree**, so 24 is a tested, shipping value —
  `tests/test_mixer_capabilities.cpp:23` asserts DM7=24 and
  `tests/test_show.cpp:119-122` round-trips `dcaCount=24` through the show file.
- Single runtime source of truth: `Application::effectiveCapabilities()`
  (`Application.cpp:439-443`), fan-out via `dcaCountChanged(int)`
  (`Application.h:124`, `refreshDcaCount()` cpp:448-456).
- Consumers all subscribe or read caps: cue grid columns
  `ColCount + m_dcaCount * DcaSubCols` with a **clamp at 64**
  (`CueTableModel.cpp:44,49-55`), cue editor (`CueEditor.cpp:89`), DCA mapping panel
  (`DCAMappingPanel.cpp:494`), feedback strip (`MixerFeedbackPanel.cpp:33,119`),
  playback bounds checks (`PlaybackEngine.cpp:362,404,412,483,810`).
- The only static 8s are *defaults overwritten when real caps arrive*
  (`CueTableModel.h:116`, `DCAMappingPanel.cpp:498`, `Show.cpp:28`).
- **One genuine gap:** the digit-key DCA shortcut maps keys 1–9 only
  (`DcaGridNav.h:30-38`); DCAs 10+ are arrow-key-navigable but not digit-addressable.
  Pre-existing (already bites DM7/SD7/Wing users), not X32-specific. The upstream ask,
  if we ever care, is a trivial `DcaGridNav` extension — **no core cap exists, so no
  larger ask is needed.**

Per the pivot brief: reported as a finding, not a gate — and the finding is that a
driver declaring `dcaCount = 24` gets all 24 groups in the cue grid, editor, mapping
panel, playback, and show file **with zero core/UI changes**.

### 2.4 Show-file compatibility — migrates, with one caveat

The show file is JSON (`ProjectFile.cpp:24-25`, schema "1.10" `Show.cpp:210`).
Console identity is confined to the `mixer` object (`Show.cpp:8-21`); cues, DCA maps,
and levels are keyed by **integer channel/DCA indices and real dB**, not driver
identity (`DCAMapping.h:61-66`, `Cue.h:96-120`, `LevelDb.h`). Switching console =
changing `mixerConfig.type`; the UI does exactly this on combo selection
(`ConnectionPanel.cpp:418-426`) and there is no remap step in `Show::fromJson` — **a
show programmed against the X32 driver opens under a StudioLive driver as-is.** Out-of
-range indices are bounds-checked at playback, not deleted. Caveat: raw
`Cue::parameters()` entries are literal console OSC paths sent verbatim
(`X32Protocol.cpp:299-307`) — any cue content stored that way does not transfer. The
Majestic's programming (DCAs, mutes, levels) is index+dB shaped and transfers.

### 2.5 Driver vs core responsibilities — everything we measured lands driver-side

Metering acquisition (X32: `parseMeters` cpp:611-628 → `channelMeter`), connection
health/keepalive/reconnect (X32: keepalive 4500 ms `X32Protocol.h:135`, dead-link at
24 s of silence h:139, 5 s connect timeout, capped backoff cpp:454-559), fader taper
(`x32FaderFromDb`/`x32DbFromFader` cpp:32-69 — the driver converts inbound positions
to dB "so consumers do not have to know which console they are looking at"
cpp:601-608), and unit conversion for processing params (trim/HPF/EQ/dyn,
cpp:341-376) are **all driver-side**. Core works purely in dB and semantic calls
(`PlaybackEngine.cpp:550-554`). Our measured curves (firmware fader table, skew
curves, meter scaling) map 1:1 onto driver responsibilities — nothing needs to change
shape to fit.

### 2.6 Toolchain and precedent

C++17 (`CMakeLists.txt:9-10`), Qt 6 (CI installs 6.11.0,
`.github/workflows/build.yml:38-42`), CMake ≥3.16, liblo for OSC *send* only
(receive is hand-rolled, `OscTransport.cpp:76-89` vs `:124-221`), Qt Test with 45
test files run in CI, and a macOS CI job exists. **Zero hits for
zlib/UBJSON/qUncompress/inflate anywhere in `src/` or `libs/`** — a native UCNET
driver would be the first binary-tree decoder in the codebase. No driver uses a
TCP+UDP dual transport (only the discovery service's UDP-probe→TCP-identify flow,
`OscProbeStrategy.h:15-26`); both transport classes exist to compose. Twelve non-X32
drivers across 4 transport styles (`ProtocolFactory.cpp:6-17` — Wing OSC, A&H
MIDI-TCP, A&H binary TCP, Yamaha SCP text TCP, DiGiCo templated OSC) prove non-OSC
consoles fit the interface; a `presonus/` directory would be the 5th manufacturer.

### 2.7 Project health — the merge-risk numbers

62 commits total (2026-01-19 → 2026-07-18), bursty (27 in Jan, 0 in Feb/Mar, 7 in
Apr, 0 in May/Jun, 28 in Jul). **One committer** (John Q. Herman, both emails;
`CODEOWNERS` = `* @johnqherman`). Every merged PR in the log is the maintainer's own.
**No CONTRIBUTING.md, no CLA, no PR/issue templates.** External-contribution appetite:
UNKNOWN (no external PR has ever been visible in the history; the live GitHub queue
was not inspectable from the clone). Settling it costs one email/issue: "would you
take a PreSonus StudioLive Series III driver?" — send it before writing C++, whatever
option is chosen.

### 2.8 Upstream drift — caught in the act, this session

Two facts in `shim:docs/PROTOCOL.md` part 1 are now wrong against v1.0.7:

- Keepalive cadence: notes say **8000 ms**; source says `KEEPALIVE_INTERVAL = 4500`
  (`X32Protocol.h:135`).
- Connect handshake: notes say connect opens with `/xinfo`; source sends **`/info`
  and `/xinfo` and connects on whichever answers** (`X32Protocol.cpp:227-232`).

Neither currently breaks the shim (we answer `/info`, and more-frequent keepalives are
harmless), but this is the drift risk of §3 demonstrated on the exact file we depend
on, found only because this evaluation re-read the source. Update
`shim:docs/PROTOCOL.md` part 1 regardless of the decision.

---

## 3. The emulation tax, quantified

What impersonating an X32 has actually cost, from the postmortems, captures, and log:

| # | Incident / cost | Magnitude | Class | Client path |
|---|---|---|---|---|
| 1 | OpenMix "disconnected for hours" — `/xinfo` arg[0] + one-directional liveness (`POSTMORTEM_2026-07-14`) | one full debugging session | impersonation semantics | OpenMix |
| 2 | TheatreMix reconnect loop — decoded-echo feedback, 114,475 msgs / 89 s, 482 msg/s (#42; fixed via `X32.c function_slash` verbatim-ack) | multi-session; never connected until fixed | echo/fan-out semantics | TheatreMix |
| 3 | `/dca/N/config` node command missing → 163,989 retries, cue engine frozen at Go (dcaBridge.ts:308 comment, dbb13cd) | one live-rehearsal outage | coverage (write-ack) | TheatreMix |
| 4 | **+60 dB preamp on four live body mics** — `/ch/09/preamp/trim 10.1` real-dB read as wire value (33f9b29) | **safety incident, confirmed at the desk** | real-units-vs-wire ambiguity | TheatreMix (`/` path) |
| 5 | **Level offset −6.0 dB would clamp to wire 0.0 = silence** — same class, caught before it fired (33f9b29, `shim:docs/LESSONS.md` §1) | safety near-miss | real-units-vs-wire ambiguity | TheatreMix (`/` path) |
| 6 | Typed-arg envelope traps — DCA bitmask read as NaN→0 clears memberships per cue; `ON` read as NaN mutes on unmute (#43/#44, b7278da) | two latent show bugs, found pre-show | slash-path encoding | TheatreMix (`/` path) |
| 7 | Coverage: bridge answers 1,040 of 15,844 gettable X32 addresses; correct fix is a table-driven responder over Maillot's schema (`shim:docs/PROTOCOL.md` §1.6) | standing engineering debt in a schema we don't own | coverage | both |
| 8 | Upstream drift: keepalive 8000→4500 ms, `/info`+`/xinfo` handshake (§2.8); earlier: "arg[0] ignored" doc error cost a session | recurring, unbounded | drift | OpenMix |
| 9 | X32-taper coupling: fader passthrough is only correct because the handler doesn't convert; a test greps `router.ts` to pin it (realUnits.ts:98-110, c30903f) | permanent fragility, actively guarded | impersonation semantics | both |

**Not the emulation's fault, listed to keep the ledger honest:** the DCA accumulation
bug and the "8 FAILs that weren't" were `decodeMaybeBuffer` misreading real Buffers —
a featherbear/PreSonus-side cache bug (734d609); the Q-curve 17% error and the
comp-attack/release corrections were PreSonus curve-model errors fixed from firmware
(46fe3f1/ab288be). **Those classes survive under every option** — they live below the
X32/PreSonus split, and under B they would have had to be re-debugged in C++.

### What a native driver eliminates, moves, and adds

**Eliminated outright — for the OpenMix path only:**
- Real-units-vs-wire ambiguity (rows 4–6): the `MixerProtocol` contract hands the
  driver dB/Hz/ms (`LevelDb.h:5-8`, `MixerProtocol.h:50-52`). The class cannot recur
  at this boundary. This is the single strongest technical argument for the driver.
- Echo/fan-out impersonation (row 2), coverage-of-someone-else's-schema (rows 3, 7),
  `/` batch parsing (row 6), X32-taper coupling (row 9), X32Protocol drift (row 8) —
  all exist only because we pretend to be an X32 at OpenMix.

**Merely moved:** liveness/keepalive/reconnect must still be designed (against our own
protocol in C, against UCNET's KA in B); meter scaling and slot mapping; the
PreSonus-side unknowns of §1.2 (diggainactive, echo suppression for any future push,
uncalibrated params) are untouched by the option choice.

**Added:** an OpenMix fork to build and rebase (B and C alike, §2.2); C++ surface (B:
a full UCNET stack, first zlib/UBJSON/dual-transport code in the tree; C: a thin RPC
client); for C, a wire contract we own and must version; a Qt 6.11 build on the
theater's Mac.

**Not addressed by any option: the TheatreMix half.** Rows 2–6 — including both safety
incidents — happened on the TheatreMix path. TheatreMix is closed-source with a fixed
driver list; it speaks X32 or nothing. The shim, its slash parser, its real-unit
guard, its ack table, and its X32 echo semantics remain in production use for as long
as TheatreMix calls cues at this venue. **The driver shrinks the shim's future blast
radius (one client instead of two, and the more forgiving one at that); it does not
retire the shim.**

### Option B's re-derivation bill, itemized

Everything below is proven-on-hardware in this repo and would need a second,
from-scratch C++ implementation under B — each with a documented way to get it subtly
wrong, most of which this project *did* get wrong once with hardware in the room:

| Fact to re-implement | Where proven | Documented failure mode of getting it wrong |
|---|---|---|
| UBJSON decode incl. `I` int16, BE floats | `shim:docs/PROTOCOL.md` part 2 §7 | featherbear's own parser throws on this console's tree |
| `CK`-chunk reassembly → zlib → 19,946-leaf tree | ibid. §1 | searching for top-level `ZB` finds zero → "no tree sent" |
| PV/PS layout, value at fixed `indexOf(0)+3` | ibid. §8 | NUL-skipping scan silently corrupts every boolean/unity write (1.0 = `00 00 80 3F`) |
| PV floats LE, UBJSON floats BE | ibid. §7 | copying a reader between them decodes garbage that often still looks plausible |
| Fader taper = 5-point piecewise-linear firmware table | `firmware-ref:docs/SKEW_AND_MID.md`, d522384 | two prior wrong models, one "confirmed" by a 0.11 ms coincidence; failure = wrong dB on a live fader |
| Skew curves, `1/k` from descriptor `mid` | `firmware-ref:docs/SKEW_AND_MID.md` | the invented interpolation was 17% off on Q and 42% off on comp release |
| Key names: `filtergroup.chG.lineN`, `name`-not-`username`, `aux/ch1` mains, `sub/*` decoy | `shim:docs/PROTOCOL.md` part 2 §§2-5 | silent no-op writes to nonexistent keys; grep-for-"sub" trap |
| Echo asymmetry + own-echo suppression | ibid. §4 | naive push forwards our own echoes → rebuilds the #42 loop |
| Meters: u16 LE, full scale 65535; MS `fdrs` = v/65536 | meterBridge.ts:69-84, d61821e | two wrong full-scale guesses already on the books |

The TS implementation of all of this is ~6,400 lines of tested source plus ~30
calibration/probe scripts and multiple console sessions. A C++ redo is realistically
3–6k lines *plus re-verification desk time* — and the near-miss record above
(`shim:docs/LESSONS.md` §"the most important thing on this page") says the
re-verification is the expensive part, because agreement with hardware is necessary
but not sufficient. **This bill is the strongest argument for C, exactly as the brief
anticipated.** C's C++ surface contains none of these facts.

---

## 4. Option comparison

| | **A — status quo** | **B — native UCNET driver** | **C — thin driver + TS bridge** |
|---|---|---|---|
| 24-DCA reachability | Never (X32 protocol ceiling) | Yes (`dcaCount=24`, core dynamic, §2.3) | Yes (same caps entry) |
| Real-units incident class (OpenMix path) | Persists | Eliminated (dB contract) | Eliminated (dB contract, carried through our wire) |
| C++ effort | none | 3–6k lines; first zlib/UBJSON/dual-transport in tree; full re-derivation bill (§3) | 400–800 lines; no PreSonus knowledge in C++ |
| Reuse of this repo's proven work | full | **near zero** (concepts only, code re-derived) | **full** (curves, rawParam, schema, tests all stay live) |
| Upstream dependency | chases `X32Protocol.cpp` drift (§2.8) | fork until merged; merge odds UNKNOWN, structurally unfavorable (§2.7); big rebase surface | fork until merged; tiny rebase surface; weakest merge story ("driver needs external bridge") |
| TheatreMix impact | serves it today | none — shim retained anyway → **two PreSonus implementations in two languages** | none — shim retained, but **one PreSonus implementation serves both** |
| Show-safety / failure modes | known, currently being verified | new C++ failure modes under live mics; re-verification burden | adds a localhost TCP hop between two processes that already both exist in the show path today |
| Maintenance (one person) | 1 codebase | 2 codebases, duplicated protocol knowledge, C++/Qt toolchain | 1 protocol codebase + small C++ shim + fork rebases |
| Show path processes | OpenMix + bridge | OpenMix only (bridge still runs for TheatreMix) | OpenMix + bridge (unchanged from today) |

**Prose on what doesn't tabulate:**

- **C's "second process in the show path" cost is smaller than it looks, here.** The
  brief's strongest argument against C assumes the bridge is a *new* process. It
  isn't: OpenMix already reaches the console through the TS bridge process today, over
  UDP loopback with an impersonated protocol. C replaces that wire with a designed
  one (TCP, framed, versioned, real units, explicit liveness) — strictly less fragile
  than what the show path runs now. The genuine residual cost is protocol versioning
  discipline and one more thing to document.
- **C's upstream story is genuinely worse than B's, and it matters less than it
  looks.** "Merge a driver that requires an external Node bridge" is a hard sell.
  But §2.7 says the realistic near-term outcome for *any* PreSonus driver is
  fork-carry: one maintainer, zero external contributors to date, no contribution
  infra. If the fork is the expected state, the fork's *size* is what matters — and
  C's is a tenth of B's. Meanwhile C funds B: the enum/caps/factory/UI/discovery/test
  plumbing is identical, and the swap from bridge-RPC to native UCNET later happens
  behind a stable `MixerProtocol` face. Ask upstream the merge question now (§2.7);
  if the answer is an enthusiastic yes with review bandwidth, that strengthens the
  case for going to B sooner — it does not change what to build first.
- **B is also gated on hardware time, not just C++ time.** Every row of the
  re-derivation bill was settled at the desk. The console is in production; dark-stage
  sessions are the scarce resource. C needs approximately zero new console time (the
  TS side is already verified); B needs a full re-verification campaign.
- **A DiGiCo-shaped shortcut was evaluated and rejected.** The in-tree DiGiCo driver
  is operator-templated Generic OSC with SD7 caps (24 DCAs) and looked like a
  zero-fork Option C. It isn't: its template surface is exactly three operations —
  `channelFader`, `channelMute`, `sceneRecall` (`DiGiCoProtocol.h:57-63`) — no DCA
  setters, no EQ/dynamics, no feedback. It cannot carry a theatrical cue workflow.
- **Killing the OpenMix side entirely (A forever) is defensible only if OpenMix never
  becomes the show driver.** Today TheatreMix runs the shows and OpenMix is the
  secondary/open path. If that never changes, the driver is strategic investment, not
  operational need — which is precisely why it should be built the cheap way (C) and
  should not cannibalize the shim-verification work that protects the software
  actually calling cues (§1.3).

---

## 5. What 24 DCAs buys this venue — honest sizing

This production runs **≤16 channels live, straight on faders** (the shim's Gitea issues §"Why Fat
Channel got reprioritized"); the live show file used 4 DCAs; nothing has ever been
assigned above group 8 (the dcaBridge startup scan warns if it is,
`dcaBridge.ts:381-397`, and has not fired in anger). **The 8-DCA ceiling does not bind
today.** The ceiling argument is headroom and correctness-by-construction (delete the
warn-and-drop class), not a current-show need — which is why it is a *finding* in this
memo and the *sequencing driver* is the emulation tax plus the safety-boundary
argument of §2.1, exactly as the brief framed it. If a future production runs
wireless-heavy with per-scene DCA repacking (the workflow TheatreMix/OpenMix exist
for), the ceiling starts to matter; the driver will already be there.

---

## 6. Risk register

Ordered by (severity × likelihood); ⚡ = can end a show.

| # | Risk | Option | Mitigation |
|---|---|---|---|
| ⚡1 | `digitalgain` writes inert (`diggainactive=0`) — gain the operator believes applied, isn't | all | Gate item 1 (§1.3): ears test before pivot |
| ⚡2 | Main-mute PV format wrong — PA can't be muted / half-mutes | all | Gate item 2: desk test + capture (#46) |
| ⚡3 | Re-derived C++ curve/offset/endianness subtly wrong — wrong dB or silent no-op under live mics, passing its own tests (the §3 near-miss class) | B | Choose C; if/when B: golden-vector corpus exported from the TS tests, byte-exact, and a mandatory desk re-verification campaign |
| ⚡4 | Bridge process dies mid-show | A, C | Already true today; console freezes at last state (`ARCHITECTURE.md` §show-safety); supervisor + auto-reconnect (#25/#26) applies unchanged; C's driver must surface `connectionLost` and reconnect with backoff |
| ⚡5 | Level offset path wrong end-to-end (unexercised) | all | Gate item 3 |
| 6 | OpenMix upstream changes `MixerProtocol`/build — fork rebase breaks | B, C | Small driver (C) rebases in minutes; pin the fork to release tags; upstream cadence is ~3–4 bursts/yr |
| 7 | Upstream never merges; fork is permanent | B, C | See §7 |
| 8 | Maintainer disappears (bus factor 1 upstream) | B, C | GPL-3.0: the fork simply becomes the venue's build; C keeps it small |
| 9 | Our private protocol (C) drifts between driver and bridge | C | Version field in the hello frame; bridge refuses mismatched major; single repo owns both ends' schema (generated constants) |
| 10 | Qt 6.11/macOS build bitrot on the theater Mac | B, C | Pin Qt via aqtinstall; document the build; keep a known-good .app zip with the show kit |
| 11 | Two cue systems (TheatreMix + OpenMix) configured against one console — operator confusion / double-driving | all | Operational rule + bridge logs which client is active; never run both in a show |
| 12 | Pan/delay silently dropped → show ≠ plot | all (shim) | Documented ack-only (#49); becomes a real feature in the driver (dB/real-unit pan is trivial there); until then keep it in the operator's known-gaps list |

---

## 7. The permanent-fork scenario

Assume upstream never merges (the structurally likely case, §2.7). What carrying the
fork costs per year:

- **Rebases:** upstream ships in bursts (~3–4 releases/yr observed). C's driver
  touches ~6 files outside its own directory (enum, caps switch, factory, CMake,
  ConnectionPanel, tests); a rebase is minutes unless `MixerProtocol` itself changes
  (once so far in project history — the dB migration, `b96f135`). B's driver has the
  same touch points plus a 3–6k-line body exposed to internal-API churn.
- **Builds:** no upstream CI for our fork; the theater Mac needs a reproducible local
  build (Qt pinned, one script) and a kept binary per show season. Est. half a day to
  set up, near-zero after.
- **Realistic total: a few hours per upstream release for C; days for B** if internal
  APIs move. Neither changes the recommendation — but the asymmetry is one more reason
  C precedes B, and the *decision to attempt upstreaming at all* should wait for the
  maintainer's answer to the one-email question in §2.7.
- If upstream *does* merge later: C-then-B means the eventually-merged artifact is the
  native driver (B), built on plumbing C already proved, with the bridge protocol
  quietly retired from the OpenMix path. Nothing built for C is thrown away except the
  RPC glue, by design.

---

## 8. Decision recap

1. **Now:** gate list (§1.3) — one desk session; tag the shim.
2. **Then:** Option C per `docs/OPENMIX_DRIVER_SPEC_2026-07-20.md` — fork OpenMix,
   add `ConsoleType::StudioLive32SX` (caps: 24 DCAs, 32 ch), thin
   `PresonusBridgeProtocol` driver, bridge-server module in this repo, golden-vector
   tests both sides. Send the upstream would-you-merge email on day one.
3. **Later, conditionally:** Option B as a backend swap inside the same driver
   registration, gated on upstream interest and a hardware re-verification budget —
   with the golden-vector corpus (spec §9) as the contract that makes C++
   re-derivation checkable instead of faith-based.
4. **Standing:** the shim remains show-critical for TheatreMix; its open items
   (#46, #48, #49, #18) stay on the board and are not cancelled by this pivot —
   they are re-prioritized behind the gate list and the driver's first milestone.
