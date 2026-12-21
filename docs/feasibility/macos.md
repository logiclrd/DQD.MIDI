# macOS CoreMIDI feasibility — P3

**Native feasibility qualified on user Intel macOS and both CI architectures, subject to explicit architectural decisions and remaining evidence limits below.** This is a test-only probe, not a production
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
  User subsequently confirmed the same conflict on SDK 26.1 and that the
  first desktop native build included a local helper-name-only workaround.
  Renamed helper `settleDelay` in corrective probe; local portable selftest and script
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


## Corrected native qualification — complete feasibility, conditional viability

Corrective source `ca535e5cecc3d7fac9bd2bde83af7960f3aaee18`.
User refreshed `host`, `notify-worker`, and `suite` logs on the same Intel
macOS 15.7.2 / Xcode 26.1.1 / SDK 26.1 host; both processes exit 0.
[macOS CI 50872848570](https://github.com/logiclrd/DQD.MIDI/actions/runs/50872848570)
succeeded on **both** actual arm64 and x86_64 macOS 15.8.3 (24H241),
Xcode 16.4, SDK 15.5, Apple Clang 17 (clang-1700.0.13.5). Both runners
built and ran the parser test and all six native modes (solo, other,
anchor, smoke, notify-worker, suite), all exit 0, not unavailable.
[Linux CI 50872848521](https://github.com/logiclrd/DQD.MIDI/actions/runs/50872848521)
also succeeded (unchanged Linux source). No P3 source CI pending as of
this qualification. Evidence-only update does not invalidate those runs.

### Evidence matrix (supersedes the earlier pending ledger)

| Test | Classification and actual evidence |
| --- | --- |
| T1 | PASS headless native init, empty inventory, stop. First-client CFRunLoop must be serviced in the tested configurations: 0/4 Add before 300 ms no-pump, 4/4 after pump; separate worker added=0 before pump, then actual Add/Remove on worker while main joins, all three hosts. User notice thread 362583, receive thread 362584; independent worker 362567, main 362564. On CI arm64 native clock timebase 125/3, x64 hosts 1/1, **not** assumed Stopwatch ticks. Prior initialization on another thread and general callback affinity not guaranteed. |
| T2 | PASS two source/two destination distinct refs and UIDs with same Unicode name, actual rename to Japanese, collision setter -10843 (UID lookup still resolves original owner); startup add/snapshot/remove retires provisional selection without retiring unrelated selections. On user churn all 100 Add and Remove notices captured (200 detailed records despite batching with SetupChanged); this bounded observation is not a universal history guarantee. |
| T3 | PASS actual group-0 protocol-1 exchange: 46 exact words to each of two independent inputs (all seven channel families on 0/15; velocity-zero note-on, release velocity, both 2-byte families, asymmetric/center/extreme bend; 20 identical repeats); two packets per input, 22/24 same native timestamp entries separated by one host tick, no unrelated-source receipt. Local malformed/unsupported framing selftest passed. Native group 3 word 23903e01 preserved, system word 10f80000 unsupported, subsequent group 0 word 20903f02 preserved. **Nonzero group must not be silently collapsed into group 0.** Group policy is an explicit C1 decision (restrict with documented diagnostic, or expose independent group domains); no MIDI2/UMP public API selected. |
| T4 | PASS exact independent C000 and CF7F receipt at selected destination; same-name alternate silent until C207 explicitly sent; four negative argument/direction rejections without native call. Unrelated outputs remained usable after loss. OSStatus 0 is acceptance only. |
| T5 | PASS controlled guards; raw stale routing characterization on all 3 hosts. User source 49582114 -> 49582126, dest 49582116 -> 49582127: former UIDs successfully assigned and diagnostic UID lookup resolves replacements; refs differ. Old UID/name property reads -50; old input subscriptions receive zero replacement events and new stale input connect -50; stale existing and fresh-port output sends both return 0 with zero replacement receipts. User old two disconnects and unpublished candidate disconnect return -50, port disposals 0. Known stale output locally rejected; explicit new token/source/dest exchange and unaffected route pass; post-native removal rejects candidate, pre-native guard rejects same retired token. Churn 100 distinct refs/0 reuse on each host (300 creations across independent runs). Actual same-ref replacement/native-operation overlap not induced; cannot guarantee old refs never retarget, especially existing direct output sends. |
| T6 | PASS property-only and synthetic local policy. Actual virtual offline setter succeeds, ref/UID unchanged, source no longer listed but native emit rc=0 and old input captures one event; after online old capture again receives one event, token remains retired. Rapid transition notice(s) observed with final property 0 (history unavailable via value read). On user host 200 churn Add/Remove records arrived only when later pumping, demonstrating batching/delay; notice ingress is not occurrence time. Simulated parent removal/offline, bounded history loss rejection passed. No actual physical driver loss, native IOError or completeness guarantee. Probe Info.available treats property-query errors permissively and printed eligible=1 even on old ref with -50; selection also independently checks direction-specific enumeration. Production must distinguish unsupported properties from invalid object, and retire on loss/ambiguity rather than infer liveness from a property-query failure. |
| T7 | PASS 100 cycles / 200 generation opens each on three hosts, separate stable source connection received 301 messages each, separate-context input survives observer stop. User 61 cycles had one old raw record, 39 had two; no inactive captures. ARM64 CI 60 cycles had two old raw records, none inactive. Intel CI 12 cycles had two old raw records; **cycle 95 old generation 199 had one raw record marked inactive** (oldRawCount=2 late=1, oldOwners=2). It occurred after the logical terminal flag; exact boundary relative to MIDIPortDispose return not instrumented. Fresh new generation and stable connection unaffected. The two expected local shared_ptr owners remained at sample time in all 300 cycles. This corroborates retention/guard strategy but not complete native quiescence, leak freedom, or a managed delivery queue's linearization. All non-stale cleanup statuses successful. |
| T8 | PASS 20 solo + 20 other + 20 anchor per host (180 total), all completed with zero cleanup failures. User initial run used the local helper rename; corrected CI reran lifecycle. No deliberate other client in solo process, but other system clients uncertain; cannot disprove conditional documented last-client disposal failure. |
| T9 | Optional legacy virtual conversion characterization on all three hosts. Explicit Note On 90 40 00 and Note Off 80 40 25 were preserved; system realtime F8 observed. Bare running-status bytes 41 0A and 42 0B became type-3 words 3032410a / 3032420b. **The fixture supplied an out-of-contract running-status packet**: Apple [MIDIPacketListAdd documentation](https://developer.apple.com/documentation/coremidi/midipacketlistadd(_:_:_:_:_:_:)) explicitly disallows running status. Treat this as negative characterization of invalid API stimulus, not evidence that physical DIN running status is broken or full legal legacy conversion is qualified. No additional legal legacy/fragmentation, IAC or physical device test; these optional checks remain deferred. |

### C1/B3 recommendation, decisions to ratify

- Use protocol-1 CoreMIDI. Preserve native ref + direction, observed
  presence token and independent generation; UID is advisory, never a
  selection/reopen/send fallback. Route to stored exact destination ref;
  do not interpret successful send as a receipt. In the tested different-ref
  replacement case even stale NEW and existing operations do not retarget.
  No universal same-ref reuse or overlap evidence; existing destination
  direct sends would be at risk if native refs are ever reused.
- Use native notifications and watch-before-snapshot; run first-client
  native CFRunLoop on an owned private worker when DQD.MIDI controls
  initialization, service promptly, retire at notice ingress and
  reconciliation (including offline/private or parent ambiguity). Observe
  directional history, fail closed on lost/malformed/ambiguous history;
  SetupChanged alone does not prove absence/continuity. No requirement
  that consuming application pumps UI, but preinitialized CoreMIDI on
  another thread is unqualified and needs a defined compatibility/failure
  policy. Do not silently substitute polling as full history.
- Per-open input port/retained native block owner with generation-specific
  refCon, independent teardown outside callbacks, terminal gate and
  bounded copied queue. The observed inactive record proves that setting
  terminal does not stop all already-in-flight native delivery; protect
  both ingress and application dispatch, keep native code/state alive
  until safe release, and distinguish logical stop from native disposal.
  Validate leak/quiescence and managed delivery ordering in B3/Q1.
- A process-resident minimal native anchor/run-loop manager is a plausible
  way to avoid the documented last-client problem and preserve first-client
  thread lifetime; not established as necessary by the trials and not
  selected by P3. Arc Direction must approve intentional process-lifetime
  resource; logical contexts/connections still deterministically close.
- Decide supported group semantics before public API: explicit group-0
  scope with diagnostic rejection of nonzero groups is narrowest option;
  group-aware logical selection is an alternative if needed. Do not merge
  distinct groups. No physical MIDI, wire-normalization guarantee, final
  OS floor/ABI, or native-to-managed clock equivalence established.
  ARM64 timebase proves raw host ticks cannot be assumed nanoseconds;
  use first managed ingress Stopwatch or validate mapping.

The feasibility implementation and expected real/virtual/manual and CI
experiments completed; no known demonstrated same-ref retarget. Conditional
viability only, pending Arc Direction acceptance of limitations and explicit
group/manager/first-client policy decisions. No production backend,
package deployment minimum or C1 work implemented.
