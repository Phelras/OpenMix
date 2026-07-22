# CLAUDE.md — this is a FORK, and what you need to know before touching it

## What this repo is

A fork of `OpenMix-dev/OpenMix` (GPL-3.0, C++/Qt6), branched `presonus-studiolive`
from **`987d579` (v1.0.7)**. We are adding a **PreSonus StudioLive driver**.

Upstream has **no plugin loading** (`QPluginLoader`: zero hits), so a driver means
carrying this fork. That cost is accepted — the fork is public and self-owned;
upstream merging is a bonus, not a dependency.

Our files live under **`docs/presonus/`** and `src/protocol/presonus/`, namespaced
so rebases against upstream stay clean.

## The three projects — do not mix them

| project | owns |
|---|---|
| **this fork** | the driver, its spec, anything C++ |
| **shim** (`TheatricalPresonus`) | the X32 emulation, the bridge, and **`data/param_claims.csv` — the master table of PreSonus parameter facts** |
| **firmware-ref** | the firmware image, parameter table, converter disassembly, captures |

**Do not re-derive PreSonus facts here.** Domains, curves, encodings and their
evidence live in the shim's `data/param_claims.csv`, validated. Cite it; don't
copy values into C++ comments where they will drift.

## Read before writing code

1. `docs/presonus/DRIVER_SPEC.md` — the build. Verified against the real headers.
2. `docs/presonus/DRIVER_EVAL.md` — why option C, and what the core actually does.
3. The shim's `docs/LESSONS.md` — 13 method rules. They are not C++-specific.

## Traps already found in the upstream source — verified at `987d579`

These were caught by reading the headers rather than assuming, and each would
have cost real time:

- **`readChannelDcaMask` returns `std::optional<quint32>`, not `quint32`**, and is
  `[[nodiscard]]`. Same for `readBusDcaMask`. Returning `quint32` does not compile
  as an override. **Do not collapse `nullopt` to `0`** — the caller distinguishes
  "unknown" from "member of nothing", and conflating them reads as "clear every
  membership."
- **`setChannelColor(int channel, int color)` takes a driver-defined palette
  index, not hex** (`ScribbleController.h:78`: `int m_highlightColor = 2; //
  driver palette index (X32: green)`). Pass the index over the wire and map it
  bridge-side; a palette table in C++ is PreSonus knowledge leaking into the
  driver.
- **Declaring a new `ProtocolType` silently disables DCA sync.**
  `DCAMappingPanel.cpp:725` gates "Sync from Mixer" on
  `protocol == OscUdp || Internal` and otherwise shows a polite dialog. That is
  the feature the driver exists to deliver, failing as a message box. **Done** in
  `aa9cd1a` (gate on `MixerCapabilities::supportsDcaSync`). It is a clean upstream
  candidate — kept local for now, parked in `docs/presonus/UPSTREAM_PRS.md`
  against the day we choose to engage the maintainer (D-002).
- **That sync path builds raw zero-padded OSC strings** (`/ch/%1/grp/dca`) and
  dispatches via `requestParameterAsync` — it does **not** call
  `readChannelDcaMask`. So the driver's raw-path escape hatch must recognise
  `/ch/NN/grp/dca` and `/bus/NN/grp/dca` even past the gate.
- **The `setDca*` defaults emit X32-flavoured `/dca/N/...` paths**
  (`MixerProtocol.cpp:23-31`). Override all three or they fall through to a
  foreign path shape.
- **24 DCAs work with zero core changes.** `dcaCount` is per-driver and the core
  is genuinely dynamic — DM7 and SD7 already ship 24, a test asserts it, and the
  show file round-trips it. Only cosmetic gap: digit-key DCA nav covers 1–9
  (`DcaGridNav.h:30-38`), pre-existing.

## The contract that makes this worth doing

`MixerProtocol` is **real units end to end** — "Levels are dB everywhere: in cues,
across the protocol API, and into each driver" (`src/core/LevelDb.h:5-8`). The
wire-value-vs-real-unit ambiguity that put 60 dB of preamp on four live mics
through the shim **cannot exist at this boundary**. Do not reintroduce normalized
0..1 values into the driver's public face.

## Testing the driver

Two levels, and they prove different things.

**Unit — `test_presonus_protocol`**, runs in CI, needs nothing but Qt:

```bash
cmake --build <build> --target test_presonus_protocol
QT_QPA_PLATFORM=offscreen <build>/tests/test_presonus_protocol
```

It drives the driver against a stub bridge written in this repo and asserts on
the frames the stub decoded off the wire. Run it under `-fsanitize=address` when
you touch anything holding a socket or a timer — a teardown use-after-free once
printed PASS on all 13 tests and then aborted, so **check the exit code, not the
summary line**.

**Cross-process smoke — `tests/e2e/smoke.sh`**, the actual end-to-end:

```bash
cmake --build <build> --target omb_smoke_driver
BUILD_DIR=<build> tests/e2e/smoke.sh          # SHIM_DIR=... if not ../TheatricalPresonus
```

It starts the shim's mock console and the **real** TheatricalPresonus bridge
(`src/index.ts`, unmodified), runs a real `PresonusProtocol` against it, and
asserts on what the **mock console decoded** at the far end.

This is the only thing in either repo that puts the two real implementations on
one socket. The unit test cannot do this job: both sides were written from the
same schema, so a shared misreading of it satisfies both at once. If the driver
and the bridge ever disagree, this is where it shows.

It crosses the repo boundary **at runtime only** — no build dependency, which is
the D-007 line. It **skips** (exit 0, with a reason) when the shim checkout or
node is absent, so CI without the shim stays green. A skip is not a pass; if you
need the coverage, run it locally with the shim present.

## Build

Qt 6.11 (pin via `aqtinstall`, matches upstream CI), CMake ≥3.16, C++17. The
driver adds **no third-party dependency** — `QTcpSocket` + `QJsonDocument` only.
That is a deliberate constraint: keep the fork trivially buildable.

## Rebasing

`git fetch upstream && git rebase upstream/master`. Upstream ships in bursts
(~3–4 releases/yr). Our touch points outside `src/protocol/presonus/` are small:
the `ConsoleType` enum, the capabilities switch, `ProtocolFactory`, `CMakeLists`,
`ConnectionPanel`, and the `DCAMappingPanel` gate. Pin to release tags.

## GPL-3.0 housekeeping

Keep `LICENSE` intact. State in the README that this is a modified fork, what
changed, and when — §5(a) requires modified files carry notices of change. Driver
code is a derivative work and is GPL-3.0 too.
