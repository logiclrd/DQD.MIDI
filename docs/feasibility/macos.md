# macOS CoreMIDI feasibility — P3

**Native qualification partial; notification follow-up pending.** This is a test-only probe, not a production
backend or final selection of API/ABI/deployment floor. Actual observed base
`ebe2a420b88dd4bf446d6110bd8738a6e8e4e923`, branch
`arc/midi-1-device-transport`, draft PR #2. No P1/P2 source/workflow changes.

## Native API evidence

Primary Apple references: [client create with block](https://developer.apple.com/documentation/coremidi/midiclientcreatewithblock(_:_:_:)),
[client dispose](https://developer.apple.com/documentation/coremidi/midiclientdispose(_:)),
[notification block](https://developer.apple.com/documentation/coremidi/midinotifyblock),
[add/remove notification](https://developer.apple.com/documentation/coremidi/midiobjectaddremovenotification),
[property change](https://developer.apple.com/documentation/coremidi/midiobjectpropertychangenotification),
[I/O error](https://developer.apple.com/documentation/coremidi/midiioerrornotification),
[UID](https://developer.apple.com/documentation/coremidi/kmidipropertyuniqueid),
[offline](https://developer.apple.com/documentation/coremidi/kmidipropertyoffline),
[receive block](https://developer.apple.com/documentation/coremidi/midireceiveblock),
[input protocol](https://developer.apple.com/documentation/coremidi/midiinputportcreatewithprotocol(_:_:_:_:_:)),
[virtual source](https://developer.apple.com/documentation/coremidi/midisourcecreatewithprotocol(_:_:_:_:)),
[virtual destination](https://developer.apple.com/documentation/coremidi/mididestinationcreatewithprotocol(_:_:_:_:_:)),
[event list add](https://developer.apple.com/documentation/coremidi/midieventlistadd(_:_:_:_:_:_:)),
[event packet traversal](https://developer.apple.com/documentation/coremidi/midieventpacketnext(_:)),
[send event list](https://developer.apple.com/documentation/coremidi/midisendeventlist(_:_:_:)),
[receive event list](https://developer.apple.com/documentation/coremidi/midireceivedeventlist(_:_:)).

- **Documented:** UID is an integer property assigned to objects; virtual
  endpoints can request a specific value subject to uniqueness. Therefore
  UID must not serve as a native incarnation cookie, nor as a fallback
  lookup. Endpoint refs are integer object references; no permanent
  non-reuse/atomic compare-and-open guarantee identified. Separate ref,
  direction, observed token and connection generation.
- **Documented:** output is directed by destination ref on each send, not
  bound by creation of the output port. Native success indicates API
  acceptance, not independent receipt or live hardware; a logical open
  cannot imply liveness. Unlike established ALSA subscriber-directed
  output, an existing CoreMIDI output generation still uses its stored ref
  on every send; actual ref reuse could therefore affect an **existing**
  generation as well as stale new opens. This is a material gate if
  reproduced, not already accepted by P1/P2.
- **Documented:** modern input creation chooses a protocol and CoreMIDI
  performs conversion when needed. Receive block runs on a CoreMIDI
  high-priority thread; per-source refCon comes from connect (null on
  virtual destination). Notification blocks can be called on arbitrary
  threads, unlike the legacy run-loop notification path. SDK packet
  traversal is variable-length, use pointer plus MIDIEventPacketNext;
  message type and word count, not status nibble scanning.
- **Documented:** offline represents temporary absence; property notices
  give property name/object, not historical value. Querying current value
  cannot reconstruct offline then online. Relevant offline/private notices
  conservatively retire tokens even if subsequent lookup appears online.
  Removal/ambiguous addition of endpoint or parent retires associated
  tokens; rename and UID changes alone should not reselect. SetupChanged
  reconciles current inventory but is not a proof of uninterrupted presence
  if detail/history missing; broad unexplained change/loss needs fail-closed
  production policy. No notification ordering/complete history guarantee
  assumed.
- **Documented architectural caveat:** Apple warns last-client disposal can
  shut down the server when no other clients remain and prevent that app
  from creating later clients. Even a successful finite test cannot
  contradict this conditional documented possibility. A lightweight
  process-resident anchor or shared manager may decouple logical context
  lifetime from native last-client teardown. Must obtain Arc Direction
  approval; this is not a selected production singleton, OS floor or
  leaked per-context resource policy.

## Probe design / known limits

Objective-C++17 blocks and CoreMIDI/CoreFoundation system frameworks,
no third-party deps; provisional compile target macOS 11.0 for modern
protocol APIs, actual SDK availability/deployment annotations to be
recorded by runner. Linux x86_64 executor (kernel 6.18.64) lacks Apple SDK,
Clang and MIDI server; no native build or I/O on it. Build runner logs SDK
and header declaration snippets. Portable C++ parser selftest passed on
Linux using g++ with warnings as errors. Shell syntax and Python runner
syntax passed. Native script on Linux exits 77 explicitly.

- Separate observer/peer native clients, virtual endpoints of both
  directions with duplicate Unicode names. Select exact refs and distinct
  tokens; register before snapshot; inspect copied add/remove/property,
  setup and I/O error notices. Log ref, UID/status, display name,
  entity/device and offline/private queries; absent parents are normal.
  Enumeration count APIs have no OSStatus; null indexed result can mean
  concurrent mutation, not successful empty inventory. Unknown property
  currently advisory for the probe; production must distinguish unsupported
  property from failed query to a vanished native object.
- Bounded preallocated append-only atomic traces. Each callback copies
  records and publishes via release; main thread consumes using acquire.
  No application delivery, console I/O, dynamic growth or teardown in
  callbacks. The notification journal begins capturing at callback ingress,
  and guards consult it before/after operations. This is a driver-thread
  probe, not a finished concurrent production state/terminal synchronization
  scheme; an in-flight journal reservation causes guard failure, not native
  atomicity. The deliberate held-application raw experiments bypass this
  guard, never a production behavior.
- Blocks capture a shared capture owner by value, and input refCon is the
  pointer to that same object. New port/owner per open, retained by block
  until native release; terminal flag prevents logical use after close.
  Raw late callbacks remain diagnosable. Trace sequence is capture
  reservation order, not universal hardware order. No proof that disconnect
  or disposal returns only after all callbacks finish. No actual managed
  delivery loop or concurrent terminal linearization implemented; before
  B3 prove callback retention/release of native blocks and explicit
  managed state/queue draining. No arbitrary application handler in callback.
- Protocol-1 UMP type 2 -> exact status/data, lengths 2 for C/D, 3
  otherwise, validate seven-bit values and padding; group recorded rather
  than silently merged. Supported non-channel UMP types are skipped by
  width; reserved type or truncated packet stops parsing locally
  (not resync by scanning). No malformed pointer passed to CoreMIDI.
  Packet and ingress mach_absolute_time ticks separate; no Stopwatch
  equivalence claim. Use first managed ingress or validated clock mapping.
  Fixture supplies explicit words and legacy byte packet for host
  conversion characterization; no claim of physical wire preservation.
- Same-UID replacement of both directions, exact old ref send on existing
  and fresh output port, new input connect on old ref, old input subscriptions,
  independent replacement receipts. If old ref now belongs to unknown
  object, skip raw invocation for safety. A check followed by an old-ref
  call is not atomic; run only on quiet test setup. Bounded 100 source
  churn creations, count repeated refs; not forced reuse, no probability
  estimate. If same ref reuse occurs only during churn after raw experiments,
  further discriminating same-ref fixture trial needed. No deliberate
  native call overlap, no service restart. Use actual removal notices
  and post-connect/pre-publication barrier to qualify local policy.
- Real virtual offline setter attempt (property-only, not genuine driver
  removal); repeated rapid offline/online notice characterization. Parent
  removal/offline and history-loss tests synthetic. No actual driver IOError
  induction or arbitrary global setup ambiguity guarantee.
- 100 reopen cycles with queued stimulus before immediate close, stable
  independent input, separate client surviving observer close, native
  cleanup statuses. No deliberate blocking of high-priority callback;
  no proof of native quiescence. Separate solo/other/anchor process runs
  must not be treated as proof no external clients exist.

## Qualification ledger

| Test | Status before native runs |
| --- | --- |
| P3-T1 | Linux native command unavailable (77); macOS CI build, actual init, enumeration, headless notification/stop pending both architectures. |
| P3-T2 | Native duplicate name, Unicode rename, startup candidate deletion, topology, UID collision pending. Empty inventory possible but not forced. |
| P3-T3 | Portable parser selftest PASS, exact multi-packet, repeated note, group/system and legacy conversion native pending. Fragmentation across legacy packets and physical raw-wire behavior not exercised. |
| P3-T4 | Fixture exact PC output, independent alternate sink, local invalid/wrong-direction validation pending. |
| P3-T5 | Raw old and new ref experiments, UID reuse, actual ref churn, guarded post-open and explicit fresh exchange pending. Native overlap and forced reuse not qualified. |
| P3-T6 | Property-only offline trial and synthetic parent/loss checks pending native suite; actual physical parent/driver offline, native IOError and notification coalescence unverified. |
| P3-T7 | Native 100 close/reopen cycles, late raw capture and independent context pending. Native quiescence and managed queue suppression are not established by this harness. |
| P3-T8 | Separate subprocess cycles solo, other and anchor pending. Cannot prove absence of external system clients. |
| P3-T9 | Optional legacy virtual conversion trial pending; no IAC/physical test. |

Provisional C1/B3 recommendation: investigate modern protocol-1 CoreMIDI
with a dedicated input port/retained block owner per generation, exact
stored ref on logical output, watch-before-snapshot and loss-at-ingress
policy, explicit generation guards, copied bounded data and no fallback.
Do not finalize group semantics, macOS minimum, client manager, native
time mapping or claims of stronger native-ref safety before evidence and
Arc Direction review. Native build and real virtual tests are outstanding;
see [README](../../probes/macos/README.md) for one repeatable desktop command.


## First desktop qualification and corrective probe

Initial source `97180d5f3a1d1780df9023d3d31e5a9136b2f9a3`.
User-supplied host and six runtime logs: macOS 15.7.2 (24G325), Darwin
24.6.0, Intel x86_64 executable, Xcode 26.1.1 (17B100), macOS SDK 26.1,
Apple Clang 17.0.0 (clang-1700.4.4.1), experimental deployment target 11.
SDK declarations confirm block client creation from macOS 10.11 and chosen
modern protocol/event-list APIs from macOS 11. Actual desktop native build
and parser selftest passed. Host timebase numer=1/denom=1, labelled
mach_absolute_time; no managed Stopwatch comparison.

- T1 partial: client init, empty source/destination inventory and dispose
  each succeeded, no GUI/run loop pump. Suite created observer and peer
  and all four virtual endpoints with rc=0. Distinct refs 47902752–47902755
  and distinct UIDs; shared Unicode display name correctly returned.
  UID/name queries succeeded; offline/private returned -10835 (unknown
  property), entity -10842 (no entity), as expected for these owned
  virtual endpoints; absent parent is not a generic liveness proof.
- T2 blocked at first object-added notice: no expected notification within
  three seconds with no CFRunLoop pumping. No later suite sections
  executed; T3 native conversion, T4–T7 and optional T9 remain unqualified.
  A native client/enumeration pass is not a notification or I/O pass.
- T8: **20/20 cycles each** in solo, other, anchor isolated subprocesses
  (60 total), all completed with zero cleanup failures and status 0.
  Solo had no deliberately retained client in that process, but other
  processes may have clients. Other retained a separate ordinary client
  and output port, then disposed them. Anchor retained one client with
  no ports or callback until exit. No recreation failure observed;
  Apple's conditional last-client caveat is not disproved.
- Initial [CI 50868806985](https://github.com/logiclrd/DQD.MIDI/actions/runs/50868806985):
  Intel macOS 15.8.3 SDK 15.5 build failed due to probe helper `pause()`
  conflicting with declared POSIX `pause` (unistd.h); arm64 cancelled.
  This compiler failure was absent on user SDK 26.1. Renamed helper
  `settleDelay` in corrective probe; local portable selftest and script
  syntax checks pass, native compile not possible in executor.

Corrective experiment: `MIDINotifyBlock` documentation allows arbitrary
callback threads; it does not guarantee delivery without a live run loop.
The same-process fixture now reports its actual add notices after an
explicit no-pump observation window, then services the first-client
thread's CFRunLoop via bounded default-mode calls during waits. Missing
notices remain assertion failures, and observed (possibly unrelated)
notices are dumped before failure. A separate fresh-process
`notify-worker` trial creates the first client on a private thread with
main thread joining, creates/deletes a fixture source and checks for
actual add/remove notices with callback thread IDs. This discriminates
a private native pump from main-thread/application GUI dependence. If
neither trial receives the expected notices, a cross-process peer test
is the next diagnostic; no polling-only substitution. No production
scheduling or manager selected, no notification or ref-incarnation
guarantee yet. A consuming process that initialized CoreMIDI previously
on a different thread is not covered by this first-client worker trial.
See the README for a focused desktop rerun; existing T8 evidence need
not be repeated manually.
