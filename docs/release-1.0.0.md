# DQD.MIDI 1.0.0 — proposed release record

**Pending final tag-based qualification and manual publication.** MIT; first stable neutral
.NET 10 device transport. No package availability is asserted by this source.

- Six managed/native Release RID combinations: win-x64, win-arm64,
  linux-x64, linux-arm64, osx-x64, osx-arm64; standard NuGet deployment;
  production native ABI v3 internally, one matched managed/native build.
- Explicit optional process preparation/context, separate input/output,
  observed directional endpoint presence and group selection, generation-bound
  connections, explicit topology/refresh, pull and cancellable wait.
  All seven MIDI 1.0 channel voice families, exact bytes, ingress timestamps
  in Stopwatch domain, per-generation ordering; explicit terminal diagnostics.
- Windows classic WinRT, Linux ALSA sequencer, macOS CoreMIDI including
  actual-main/exclusive host preparation. No backend development tools at
  runtime, no automatic port selection, reconnection, echo or sends.
- [README](../README.md), [contract](transport.md), [ABI](native-abi.md),
  [packaging/qualification](packaging.md), backend limitations:
  [Linux](backends/linux.md), [Windows](backends/windows.md),
  [macOS](backends/macos.md). [Heresy M2 handoff](heresy-m2.md).
- Q1 actual independent package qualification is recorded separately in
  the packaging ledger. No physical/older-OS, Linux/Windows ARM64 traffic,
  unobservable metadata, rare recovery, perfect physical identity, leak-free
  or loss-free hardware claim. FDD/SCD only.

Arc Direction completes the durable record after verification (for example as
the eventual GitHub release notes and arc ledger, not by changing the source
of the already-qualified artifact):

| Evidence | Required value |
|---|---|
| Package | DQD.MIDI 1.0.0; DQD.MIDI.1.0.0.nupkg |
| Exact tag / source | Existing release-1.0.0 tag; its peeled commit must match the exact source SHA used throughout qualification |
| Workflow | Stable run link, attempt, build ID |
| Artifact | ID, exact link/name, expiry, package byte size and SHA256 (not Actions ZIP SHA) |
| Entry digests | qualification.json managed SHA and six native digests, recorded producer toolchain/inspection |
| Independent consumers | Six native producers, pack, eight hosted consumer job links/results including actual provider scope; exact-head regressions |
| Owner | Confirms manual upload of exact artifact, no automated publication |
| Public verification | Listing/version, nuspec identity and source, managed/six native entries match qualification manifest after possible repository signing; fresh public-only exact restore and matching-host publish/load/smoke |
| Handoff | PR #8 integrated, final tagged candidate qualified, exact tag verified, release/arc evidence linked, Heresy M2 consumes verified version |

No version overwrite, repacking or tag movement. A canceled/failed stable
run remains unqualified until all required jobs succeed. Partial retries may
complete the same immutable logical build; a new source or logical build ID
requires a coherent rebuild.
