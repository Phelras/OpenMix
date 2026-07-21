# Upstream PR candidates — DEFERRED (kept local for now)

**Decision 2026-07-21 (AJ): both changes stay on our fork; do not open PRs
against `OpenMix-dev/OpenMix` yet.** Both are already on `presonus-studiolive`
and need nothing further to build and run here. This file records what is
*ready* to offer upstream if and when we choose to — it is a parked option, not
a to-do.

Neither change mentions PreSonus, so either can be lifted onto a clean branch off
`upstream/master` later without dragging driver code along. When that day comes:

```bash
git branch pr/<name> upstream/master
git checkout pr/<name>
git cherry-pick <sha>          # the SHAs below
```

---

## Candidate 1 — Gate DCA sync on a capability, not the transport type

**Commit:** `aa9cd1a` (already on `presonus-studiolive`)

`DCAMappingPanel`'s "Sync from Mixer" was gated on
`caps.protocol == OscUdp || Internal`, conflating a capability with a transport.
Now gated on `MixerCapabilities::supportsDcaSync` (default `true`; the eight
non-OSC A&H consoles set `false`, so behaviour is bit-identical). A refactor, no
feature change.

Draft PR body, for later:

> Decouples "Sync DCAs from Mixer" from the OSC transport. Adds
> `bool supportsDcaSync` (default true — no existing console changes behaviour)
> and gates on it instead of `ProtocolType`. The eight consoles on MIDI-TCP /
> binary-TCP are set false, preserving current behaviour bit-for-bit. Enabling
> them is a separate question for someone who can confirm those protocols answer
> a DCA read.

## Candidate 2 — Quote the Sparkle framework path so a space builds

**Commit:** the sparkle fix on `presonus-studiolive`

`target_compile_options(... PRIVATE -F${sparkle_SOURCE_DIR})` passed the path
unquoted; a source tree with a space in its path split the `-F` flag and Sparkle
headers were not found. The adjacent `target_link_libraries` already quotes the
identical path. One-line consistency fix, no effect on spaceless paths.

---

## Why deferred, and what would un-defer it

D-002 (shim `DECISIONS.md`) notes these are the cheapest test of whether the
maintainer engages — which decides whether native-UCNET option B ever has an
upstream home. That test is worth running *eventually*. Deferred for now because
the immediate goal is a working driver on our own fork, and an open PR is a
thread to tend, not a dependency. Revisit when the driver does something
show-useful and there is appetite to engage upstream.
