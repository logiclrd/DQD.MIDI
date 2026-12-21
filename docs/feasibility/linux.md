# Linux ALSA sequencer feasibility — P2

**Awaiting real desktop virtual qualification.** P2 does not implement a
production backend. Source analysis supports a stronger *completed deletion*
property for established subscriptions compared with P1's stale new-open race,
but no universal native-incarnation guarantee has been proved.

## Starting state / environment

Arc: Cross-platform MIDI 1.0 device transport; Step 2 (P2).
Observed branch/head `arc/midi-1-device-transport` /
`ea5f27ca65b690f1c70e5d1d043951e353a173d1` exactly matches specification;
PR #2 draft, no intervening changes. P1 remains untouched.
Executor Debian 13.7 x86_64, kernel 6.18.64, GCC 14.2.0,
runtime libasound 1.2.14 (queried via snd_asoundlib_version).
No installed ALSA pkg-config development package or /dev/snd/seq.

Actual test: compiled `probe.cpp` with GCC C++17, -O2 -Wall -Wextra
-Werror -pthread, using temporary upstream **v1.2.14** public headers
from the ALSA lib repository (minimal aggregate include outside Git) and
linking the installed `libasound.so.2` directly. Local selftest passed.
Both smoke and suite reached actual `snd_seq_open(default, DUPLEX,
NONBLOCK)`, returned -2/ENOENT, exit 77. Native library reported missing
/dev/snd/seq; executor also reported socket operation not permitted.
No native initialization, enumeration, subscription, I/O, latency or
lifetime experiment ran. This is not a simulated backend or an empty
inventory. Standard pkg-config build is assigned to CI/desktop, not asserted
from this temporary header/link route. No kernel or development package
installed in executor. Arm64 build/runtime untested. Linux CI is a separate
x64 Ubuntu 24.04 build + selftest + native attempt; missing sequencer is
reported explicitly, not an I/O pass. See [probe README](../../probes/linux/README.md).

## Documented API vs versioned implementation

Primary ALSA references: [sequencer interface](https://www.alsa-project.org/alsa-doc/alsa-lib/seq.html),
[event API](https://www.alsa-project.org/alsa-doc/alsa-lib/group___seq_event.html),
[event definitions](https://alsa-project.org/alsa-doc/alsa-lib/group___seq_events.html),
[port API](https://www.alsa-project.org/alsa-doc/alsa-lib/group___seq_port.html),
[subscription API](https://www.alsa-project.org/alsa-doc/alsa-lib/group___seq_subscribe.html),
[MIDI event coder](https://www.alsa-project.org/alsa-doc/alsa-lib/group___m_i_d_i___event.html).

- **Documented:** ALSA creates a client per opened sequencer. Native address
  is numeric client:port. READ/SUBS_READ and WRITE/SUBS_WRITE respectively
  permit selection as remote source/sink. Subscriber-directed delivery is
  to the source port's subscribers; ordinary address-directed delivery
  instead selects a numeric destination. Direct queue mode avoids scheduled
  dispatch; snd_seq_event_output_direct avoids user-space buffering.
  System client 0 port 1 announces lifecycle changes. Nonblocking input
  reports -EAGAIN when no events, -ENOSPC when FIFO overran and events were
  lost; FIFO is cleared on overrun. ALSA event structures encode signed pitch
  bend and independent channel data. Coder can omit running status unless
  configured otherwise; it can produce compound messages, so not all coder
  results are valid channel messages.
- **Source, not contract:** inspected Linux upstream tag
  [v6.18 seq_ports.c](https://github.com/torvalds/linux/blob/v6.18/sound/core/seq/seq_ports.c),
  [seq_clientmgr.c](https://github.com/torvalds/linux/blob/v6.18/sound/core/seq/seq_clientmgr.c),
  [seq_system.c](https://github.com/torvalds/linux/blob/v6.18/sound/core/seq/seq_system.c),
  ALSA lib [v1.2.14 seq.c](https://github.com/alsa-project/alsa-lib/blob/v1.2.14/src/seq/seq.c)
  and [seq_midi_event.c](https://github.com/alsa-project/alsa-lib/blob/v1.2.14/src/seq/seq_midi_event.c).
  This is an identified upstream version, **not** proof of the executor's
  exact 6.18.64 build or the user's desktop's kernel semantics.
- **Established subscription:** `snd_seq_delete_port` removes the old port
  from the client list, `port_delete` waits for use references and clears
  both source and destination lists via `clear_subscriber_list`, removing
  the counterpart subscription. `snd_seq_ioctl_delete_port` broadcasts
  PORT_EXIT after deletion. `snd_seq_ioctl` serializes user ioctls per
  client, so synchronous delete then create at the same address is stronger
  than independent numeric-address sends. `seq_free_client1` removes the
  client from the table and temporarily reserves its slot until port cleanup
  and reference drain. An already-open dedicated sender using subscribers
  should have no route after completed remote deletion, even if an address
  is reused, and an old dedicated receiver no subscription from replacement.
  The probe asserts this separately from local observation.
- **Concurrent deletion caveat:** `__deliver_to_subscribers` holds the source
  subscription-list lock, checks both sides ready, but copies the stored
  numeric destination into the event; normal delivery resolves destination
  by address. It is not an incarnation-carrying destination reference.
  User client delete/create ioctls are serialized; this does not establish
  universal kernel-driver interleavings (`snd_seq_kernel_client_ctl` has
  a different locking path), future versions, or scheduled events.
  Probe includes an interleaved bounded send/delete trial, not a proof of
  syscall overlap or a general lifetime theorem.
- **Stale new open:** `snd_seq_ioctl_subscribe_port` looks up current sender
  and destination, checks permissions, then connects the ports; no observed
  incarnation compare. If A was replaced by B at the same address before
  notification ingress, an old A selection can subscribe to B. Same class
  of residual race as P1, separate from established subscription retargeting.
  Pre/post observation checks are necessary but cannot close this native
  gap; P2 tests both with explicitly held ingress and a post-subscribe
  barrier. No polling, rebind, fallback or implicit send.
- **Return value:** `__deliver_to_subscribers` can return zero deliveries.
  `snd_seq_write` treats nonnegative enqueue/direct-dispatch result as
  success and counts bytes; `snd_seq_event_output_direct` returns write
  result. Native acceptance does not mean any subscriber, much less hardware,
  received an event. Test raw sends with removed/no subscriber and compare
  with guarded sends and independent peer receipts. Query existing
  subscription and reject known loss, not query+send atomicity.
- **Permissions:** `check_subscription_permission` checks NO_EXPORT only
  for third parties and checks the remote side's READ+SUBS_READ or
  WRITE+SUBS_WRITE (skips checks on caller-owned side). Normal dedicated
  local input port needs WRITE, output READ; omit *local* SUBS caps,
  retain NO_EXPORT, initiate subscription from own handle. This should
  allow ordinary remote connections without unnecessarily granting remote
  owners the ability to add a route to our private port; observe whether
  remote unsubscribe is then denied, and always retire actual removal.
  A diagnostic variant enables local SUBS caps to show counterpart route
  changes and remote unsubscribe are possible despite NO_EXPORT.
  `snd_seq_port_connect` checks exclusivity on both sides, not a local-only
  single-subscriber guarantee. Avoid exclusive remote access unless specifically
  warranted. Direct incoming events can still arrive at WRITE port from an
  unintended source; check source/destination and connection generation,
  terminalize unexpected route/source. A hostile process is outside scope.
- **Topology chronology:** announce events contain numeric address, not
  historical port attributes or a unique revision. `seq_free_client` emits
  CLIENT_EXIT after releasing registration mutex; replacement CLIENT_START
  may race a late EXIT. Do not assume total lifecycle order across clients
  or that snapshot is atomic. Subscribe first, enumerate provisional state,
  process queued events in FIFO order before publishing. Retire on START
  ambiguity/EXIT, reconcile current info (including possible replacement
  already present after a late EXIT), conservatively mint new tokens.
  A PORT_CHANGE query reads current capabilities, not the historical ones:
  a rapid disable/re-enable before ingestion may be indistinguishable from
  metadata-only change. This is a separate observed-state limitation;
  cannot both preserve rename tokens and infer an unobserved capability
  transition. If stricter behavior is required C1 must discuss it rather
  than assume historical state. On known FIFO loss invalidate all presence
  and connections sharing it; no polling as a history proof.
- **FIFO and old local addresses:** `snd_seq_read` dequeues per-client cells
  and checks overrun. Port deletion clears the port's subscriptions, not
  an explicit per-destination purge of already received FIFO records.
  `snd_seq_ioctl_remove_events` input removal clears the *whole* FIFO;
  cannot use it without losing topology history. Libasound can already
  have prefetched records. The raw local reuse test leaves old records
  queued, then creates identical local address; a separate guarded path
  terminalizes, deletes, drains both lib and kernel FIFO with normal event
  handling before reuse. This only addresses controlled subscriptions and
  immediate fixture sends; delayed numeric-address directed events and
  cross-client topology ordering are not universally fenced. Dedicated
  connection handles/fresh local ports reduce cross-generation ambiguity;
  close the whole old handle after ingress joins, not merely reuse an
  address in the same FIFO.

## Probe design / interpretation

- C++17 probe plus separate ALSA fixture handle and independent receiver
  using libasound MIDI coder with running status off. Each normal open
  creates fresh private local port, one explicit subscription, independent
  generation; observer tracks two direction-specific tokens per remote
  address. Source and destination together gate data. The control port
  and probe-owned clients are excluded; system and non-MIDI type ports
  not offered. MIDI_GENERIC + capability masks + not INACTIVE is the
  experimental inventory filter, not final product compatibility policy;
  confirm MIDI-type flags and UMP behavior on real systems before B1.
  Names are native bounded byte strings, reported by libasound as C strings;
  log hex, handle empty/null names without identity change. No encoding
  guarantee relied on; use loss-tolerant UTF-8 presentation in production
  if appropriate. Invalid UTF-8 fixture not yet exercised.
- Fixture and observer ordinary operations are single-threaded with
  synchronous direct dispatch and explicit drain barriers. This avoids
  interactive console/worker starvation. One handle per thread during
  dedicated worker and concurrent send test, no competing libasound calls.
  Diagnostic trace is synchronous on driver thread except worker(s);
  this is a bounded experiment, not a production real-time queue/lock
  architecture. Worker poll also checks prefetched user-space input;
  stop pipe wakes, join before unsubscribe/delete/close.
- Reconstruction handles exactly seven structured families, rejects malformed
  channel, note, velocity, control, signed bend, lengths; no generated
  semantics or unsupported system event. Copy byte values before next
  ALSA receive; independent fixture coder compares peer output, literal
  expected bytes compare input. May not reproduce normalization already
  performed in real ALSA raw MIDI/UMP translation before sequencing;
  actual raw MIDI wire input vs virtual structured behavior unverified.
- CLOCK_MONOTONIC ns captured immediately after dequeuing; no claim of
  Stopwatch equivalence. Preferred production capture in managed ingress
  as early as practical, or establish actual mapping and precision on
  each supported runtime before labelling native ticks as Stopwatch.
- Main shared FIFO bounded by native queue and explicit test drain;
  real ENOSPC test attempts pool resize and 4096 events. A receive error
  invalidates all observer tokens/generations; no automatic recovery.
  Context disposal closes remaining native ports. Production must arrange
  prompt native release for terminal connections, bounded trace-free ingress
  and precise opening-candidate gating. Probe retains terminal records and
  ports until explicit diagnostic cleanup, not yet production teardown.

## Evidence and pending qualification

| Test | Executor / evidence status | Desktop suite |
| --- | --- | --- |
| P2-T1 build and headless availability | Temporary upstream-header build and local selftest PASS; native open -ENOENT, smoke/suite exit 77. Standard build/CI pending. | smoke + suite |
| P2-T2 inventory and startup lifecycle | Documented APIs, source inference and scripted assertions; not executed | suite |
| P2-T3 exact bytes, order, unsupported, malformed, burst | Local representation selftest PASS; actual structured exchange not executed | suite |
| P2-T4 independent exact PC and invalid/stale | Local PC bounds PASS; actual peer delivery not executed | suite |
| P2-T5 old subscription and stale new open | Source inference only; neither address reuse nor no/actual delivery observed yet | suite |
| P2-T6 subscriptions, permissions, failures | Source inference only; native rc and independent peer pending | suite |
| P2-T7 old local FIFO, 100 cycles, worker shutdown, interleaving | Implementation compiled; actual runtime concurrency/port/client reuse untested | suite |
| P2-T8 FIFO loss | Documented ENOSPC behavior, actual overrun and loss guard in suite not executed | suite |
| P2-T9 physical input | Optional, not exercised; not in scripted isolation fixture | optional later |
| x64/arm64 native load/runtime | x64 library link + unavailable path only; arm64 untested | B1/Q1 |

## Provisional recommendation for C1/B1

Use ALSA sequencer with private dedicated local ports, a single explicit
subscription per connection, no local SUBS caps where own side can initiate
and NO_EXPORT, immediate subscriber-directed PC output (never address
fallback). Preserve native key vs observed token vs connection generation.
Aim for more robust lifetime separation than mere ALSA numeric port
validation: compare shared FIFO with per-connection handle costs, guard
selection before/after subscribe, fail closed on loss and unexpected routing.
One FIFO offers natural dequeue order for topology/data but makes event
loss context-wide and port-reuse barriers important; separate handles
avoid old local FIFO reuse but need topology state synchronization, not
a claim of a common global FIFO. Prefer effective port/handle ownership and
join before native close. Require stronger guarantees wherever the actual
tests and native evidence support them; stale new opens remain inherently
non-atomic. Do not adopt final ABI, native dependency baseline or OS floor
in P2. Runtime libasound shared library/device availability is optional;
building the probe needs matching headers and compiler, consumers should
not need those. Desktop test results are essential before a positive
Linux feasibility disposition. No package, final .NET Stopwatch mapping,
physical/ARM64 qualification or production API decided here.
