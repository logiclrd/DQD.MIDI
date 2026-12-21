# Linux ALSA sequencer backend (B1)

## Native asset and prerequisites

Build with C++17, CMake, Threads and system ALSA development headers
(`libasound2-dev` on Ubuntu). The production artifact is
`libDQD.MIDI.Native.so`, flags=0, sole export `dqd_midi_get_api` via a
linker version script. Neutral net10.0 managed consumers use ordinary
runtime resolution. Consumers require the dynamic libasound.so.2 runtime
and access to the classic ALSA sequencer (normally /dev/snd/seq); neither an
audio device nor display, developer toolchain or application UI is required.
No native initialization on managed assembly load. NuGet packing remains
disabled pending other production assets and Q1. Ubuntu 24.04 x64/arm64
are provisional build targets, not a minimum supported OS or proof of
compatibility with older glibc, libstdc++, ALSA or kernel combinations.

## Shared policy and private ABI

`native/common/policy.hpp` extracts C1's bounded ring, state, identity and
selection epoch allocation, route reservation/publication guard, first-cause
retirement, invalidation, capture, MIDI validation and Stopwatch-domain clock.
The deterministic C1 shim exercises this code, retaining fake-only physical
inventory, fault controls, and delayed completion. Linux owns ALSA handles,
resource pins, native error domains, command completion and topology-specific
reconciliation independently; no shim/test controls linked into production.
B2/B3 can reuse policy without assuming the ALSA worker or numerical keys.

ABI layouts/table/version remain unchanged. The existing snapshot error
output now reports a nonauthoritative observation diagnostic; the additive
public `MidiInventory.Diagnostic` property exposes it even without a route.
History control overflow reports ABI history-loss code; actual ALSA negative
results retain ALSA domain, code and operation text, including actual ENOSPC,
and first terminal retains diagnostic operation (observer/receive/send/backend).
An unsuccessful Refresh reports the specific failure; a genuine cleanup
failure invalidates future observations and prevents recovery on that context.
Context disposal/finalizer has no separate error-return channel; cleanup
failures during final destruction cannot retroactively revise cached terminals.

## Authority, eligibility and ownership

- Distinct directional observations are keyed only internally by client:port
  plus direction, group 0 confirmed and all others unsupported. Display port
  name plus client:port and client name detail; bounded UTF-8 with managed
  replacement of invalid bytes. No name-based exclusion or routing.
- Classic sequencer client, system announce subscribed before first snapshot.
  Enumerate explicitly marked conventional MIDI types (MIDI_GENERIC plus
  GM/GS/XG/MT32/GM2), with remote READ/SUBS_READ or WRITE/SUBS_WRITE.
  Exclude system, inactive, NO_EXPORT, UMP endpoint/broadcast and non-MIDI
  types. Stable newer UAPI bit numbers let older headers filter inactive/UMP
  endpoint flags. Ordinary classic software/hardware qualify; a UMP-only
  endpoint is excluded. Legacy per-port views with conventional type bits
  may be converted by ALSA; no UMP API or physical/UMP-provider fidelity
  guarantee. Kernel UMP broadcast endpoint patch explicitly omitted
  MIDI_GENERIC, unlike individual converted group ports
  (https://lists.openwall.net/linux-kernel/2023/05/19/410).
  Additional hardware/provider compatibility remains a qualification item.
- Subscribe, enumerate bounded provisional snapshot, process ordered queued
  notices and verify exact announce subscription before authoritative
  publication. Refresh scans without clearing queued history, reconciles
  missing/current ports and drains notices. START/EXIT fence affected
  presence first then reconcile current metadata; CHANGE preserves unaffected
  direction and rename identity. Client EXIT/START similarly fence client.
  ALSA notices are address-based, not immutable historical capabilities;
  rapid changes before the query may omit intermediate attributes. Matching
  current address cannot restore retired IDs. P2 pre-observation stale NEW
  open limitation remains; no absolute compare-and-open or physical identity.
- One exclusive native owner thread per context, one eventfd, one independent
  nonblocking duplex sequencer client/FIFO for topology, and one independent
  client/FIFO and private port per generation (both directions). No shared
  capture FIFO between generations. Worker is sole caller for handles after
  synchronous initialization; managed threads only hold short native state
  guards and submit bounded commands. Poll is interruptible via eventfd;
  every pass drains nonblocking in bounded batches, including prefetched
  libasound events even when fd no longer readable. Quiescence before opening
  or sending bounded at 8192 notices; failure invalidates history rather
  than starving indefinitely. EINTR retried, EAGAIN no event, ENOSPC explicit
  loss, poll/other failures fail closed. Native system calls are outside the
  ingress mutex; worker joins outside it. No per-message allocations in
  library capture; no assertion about libasound allocation or hard realtime.
- Open reserves generation under shared guard before worker starts ALSA
  setup. One private NO_EXPORT port with only receiver WRITE or sender READ,
  one own-initiated subscription. Check subscription and subscriber count,
  drain observer before publishing completion, recheck selection on
  publication. Input dequeued before publication is excluded; timestamp and
  enqueue after publication immediately eligible. Physical arrival before
  publication but dequeue after it is governed by ingestion boundary.
- Send worker pins the generation-local handle (never rebound), queries
  intended subscription and exactly one subscriber, drains topology and
  checks generation again before direct subscriber-directed send. No fallback
  remote numeric destination, resubscribe or retry. Close overlapping the
  guarded in-flight operation cannot undo acceptance. Query/send are not
  atomic: acceptance is not delivery, and zero subscribers may accept.
  P2 controlled completed deletion evidence supports established-subscription
  safety, not every native interleaving. Unexpected local/remote subscription
  notices, native receive source/destination mismatch, and known unsubscribe
  terminate route. Input also queries its intended subscription/count on the
  first supported channel event of each bounded drain batch. Exact subscription
  queries can report EINVAL when the sender client/port disappears, or
  ENOENT/ENXIO when the subscription/port is absent; these are route loss,
  with the original native error preserved, even before announce is ingested.
  NO_EXPORT is not
  an authentication guarantee.
- Logical retirement clears data under guard, first terminal out of ring.
  Worker reclaims terminal native handles independently of managed polling;
  abandoned reservation stays bounded until worker can release. Cleanup
  unsubscribes, deletes and closes (already-absent unsubscribe accepted),
  then different generation uses fresh handle/FIFO even if numbers reused.
  Shutdown wakes and fences all, worker closes resources and joins before
  context memory destruction. No application callbacks or detached threads.
- 64 observations, 64 slots (including pending/unreclaimed), 64 public waits.
  Production 1024 x 32B records per slot (~2 MiB across 64), 256 x 1200B
  ordered change records (~300 KiB); additional inventory (~75 KiB),
  control/terminal state and bounded per-route requests. Fixed native state
  allocation, one stack-owned synchronous send request per slot and one
  refresh request; managed gate serializes normal synchronous operations.
  Exhausted inventory/history invalidates, not truncate. Input ring / native
  input FIFO loss retires only the generation. Topology FIFO/history loss
  invalidates context and all observations/routes. Explicit refresh opens
  fresh observer FIFO, fresh tokens, and emits Recovered; no auto reopen.
- Structured channel events checked for exact family, channel, signed bend,
  7-bit data, length; unsupported valid non-channel events skipped. Capture
  CLOCK_MONOTONIC ns just after successful native dequeue, before processing
  or waiting for ingress guard. C1 bracketing checks remain. Sequence and
  dequeue generation validation under native guard, no managed prefetch.

References: [ALSA sequencer](https://www.alsa-project.org/alsa-doc/alsa-lib/seq.html),
[event](https://www.alsa-project.org/alsa-doc/alsa-lib/group___seq_event.html),
[port](https://www.alsa-project.org/alsa-doc/alsa-lib/group___seq_port.html),
[subscription](https://www.alsa-project.org/alsa-doc/alsa-lib/group___seq_subscribe.html),
[P2 actual evidence and limitations](../feasibility/linux.md).

## Qualification commands and current evidence

From repository root with .NET 10 SDK and CMake/g++/libasound development
headers installed:

```sh
bash tests/linux/run.sh 2>&1 | tee b1-linux.log
# In Bash, inspect PIPESTATUS[0] (0 = virtual test process passed;
# 77 = actual sequencer unavailable, not I/O evidence).
```

No root, host MIDI configuration changes, driver/module installation or
physical output selection required. Peer is a separate ALSA fixture library
occasionally sending to discovered private fixture route, and uses libasound's
MIDI event byte encoder/decoder independently of the production structured
codec. The consumer uses public DQD.MIDI API only. The process reports
individual PASS/UNEXERCISED records; unexercised items are not qualified.
The second process is an explicitly test-only executable (table flags=1),
compiled from the actual backend with extra barriers after initial snapshot,
after native subscription, before an already-pinned send, before an input
subscription query, and before worker drain. It uses real independent ALSA fixture ports to test startup mutation,
abandonment/post-open loss, pinned send/close and FIFO floods. If actual
receive ENOSPC is not seen, a separately labelled injected negative dequeue
result exercises the actual worker's loss handling. No such hooks or test
exports in production library. Native overrun counts only if the actual
read returns ENOSPC, not from sender errors or injected results.
CI matrix builds system-header production x64/arm64 and loads from neutral
consumer output without resolver. Existing C1 matrix remains separate.
No physical input required for B1, physical sanity/Q1 outstanding.

Executor Debian 13 x64 GCC 14.2, kernel 6.18.64, installed libasound.so.2,
no sequencer, system dev headers, CMake or .NET SDK. Local compile used
upstream alsa-lib v1.2.14 sequencer declarations in temporary include
wrapper, linked installed runtime (not a substitute for system-header
CI build). ELF x86-64, dynamic NEEDED libasound.so.2/libstdc++.so.6/libc.so.6;
sole production export checked. Direct ABI loader/create five times gave
status FAILED, domain ALSA, code -2 and no fd increase. **Not** managed
consumer or native exchange qualification. Independent codec vs libasound
byte converter 1792 cases PASS; C1 native regression 14270 assertions PASS.
Initial implementation `578d3a7ac81ea2b744c0f446d47bf64b8f377ebe`:
[Linux CI 50901585388](https://github.com/logiclrd/DQD.MIDI/actions/runs/50901585388)
success on x64/arm64, system ALSA 1.2.11, .NET 10.0.16, actual ordinary
managed load and ALSA domain code -2, independent peer -2 (exit 77,
native I/O NOT executed). [C1 CI 50901585396](https://github.com/logiclrd/DQD.MIDI/actions/runs/50901585396)
all six jobs success, 2067 managed assertions per RID. C1 local ASan/UBSan
pass (leak detection disabled); fault variant local compile and native
unavailability only. Latest follow-up CI and real desktop suites pending.
Do not infer actual native exchange, real FIFO overrun, physical/device
provider compatibility, robust concurrency, leak or performance success
from source review or feasibility probe.
