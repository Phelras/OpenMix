# Upstream PR drafts

Two changes worth offering to `OpenMix-dev/OpenMix`. Both stand on their own —
neither mentions PreSonus. Staged as clean branches by `prep-upstream-prs.sh`.

**Why bother, given the fork is self-owned (D-002):** these are the cheapest
possible test of whether the maintainer engages at all. That answer decides
whether a native PreSonus driver ever has an upstream home, or is fork-forever.
Send them **before** investing more in the driver — the response shapes the plan.

---

## PR 1 — Gate DCA sync on a capability, not the transport type

**Branch:** `pr/dca-sync-capability` · **Commit:** `aa9cd1a`

**Title:** Decouple "Sync DCAs from Mixer" from the OSC transport

**Body:**

> `DCAMappingPanel`'s "Sync from Mixer" is gated on
> `caps.protocol == ProtocolType::OscUdp || Internal`. That conflates a
> capability ("this driver can read DCA assignments back") with a transport
> ("this driver speaks OSC"). A console that can answer DCA queries over any
> other transport is silently refused, as a dialog rather than an error.
>
> This adds `bool supportsDcaSync` to `MixerCapabilities` (default `true`, so no
> existing OSC/loopback console changes behaviour) and gates on it. The eight
> consoles currently on MIDI-TCP / binary-TCP transports (Allen & Heath
> SQ/Qu/GLD/Avantis/dLive) are set `false`, preserving their current behaviour
> bit-for-bit.
>
> No feature change: this is a refactor that makes the capability addable per
> driver. Enabling it for the A&H consoles is a separate question for someone who
> can confirm those protocols answer a DCA-membership read.

**Note for the reviewer:** behaviour is identical for every shipping console.
Verified: the eight `false` entries are exactly the non-OSC, non-loopback ones.

---

## PR 2 — Quote the Sparkle framework path so a space builds

**Branch:** `pr/sparkle-quote-framework-path`

**Title:** Quote `-F${sparkle_SOURCE_DIR}` in `target_compile_options`

**Body:**

> On macOS, `target_compile_options(... PRIVATE -F${sparkle_SOURCE_DIR})` passes
> the framework search path unquoted. A source tree whose path contains a space
> (e.g. `~/My Projects/OpenMix`) splits the `-F` flag on the space and the
> Sparkle headers are not found, failing the build.
>
> The adjacent `target_link_libraries` call already quotes the identical path
> (`"-F${sparkle_SOURCE_DIR}"`); this makes the compile flag consistent. No
> effect on paths without spaces.

One-line change. Found because this fork was developed under a path with a space
in it.

---

## After sending

Record the outcome in `docs/DECISIONS.md` (shim) under D-002 — a responsive
maintainer moves option B (native UCNET) up; silence confirms fork-forever and
keeps option C the end state. Either way it is data the roadmap needs.
