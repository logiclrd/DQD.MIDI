# macOS CoreMIDI backend — B3 history and host contract

The following historical checkpoint is not P3 requalification or ordinary
managed public-API qualification. The prior external first-client compatibility
gate was genuinely failed; the subsequent Arc Direction decision narrows the
supported host contract, not the historical result.

## Supported host process contract (ratified continuation)

On macOS, the application must explicitly call
`MidiContext.TryInitializeProcess(dispatchToMainThread)` before any other same-process integration
initializes or independently uses CoreMIDI. After preparation, use DQD.MIDI
exclusively in that process for its lifetime, including dependencies.
Other processes, system services, drivers and hardware are unaffected.
The library cannot verify that the application has honored this contract;
violations may yield undetectably stale observations. Mixed use is unsupported
even when a separately serviced prior owner happens to work. Successful
preparation means the library established its own anchor, not that its caller
honored the contract or that future context/endpoint availability is guaranteed.
Ordinary `TryCreate()` is required to reject an unprepared process distinctly,
without activation. Windows/Linux retain ordinary no-preparation creation.
On macOS 15+ with the UMP metadata manager, supply a main-thread
dispatcher and continue serving the actual OS main loop for the lifetime
of metadata. The private first-client owner and the host main loop are
separate obligations. Older runtimes need no dispatcher. Successful
preparation does not prove future loop service.
See [transport contract](../transport.md) and [private ABI](../native-abi.md).

The continuing native first-client test preserves the three isolated
scenarios and resumed-loop control. Library-first is required to deliver
actual history. The formerly blocking unserviced external-first scenario is
characterization: exit 78 now requires successful resumed-loop delivery of
both exact Add and Remove pairs; missing/invalid resumed evidence fails.
A future OS may deliver notifications even before servicing that loop
(exit 0); this does not broaden the supported contract. The serviced prior
owner remains a positive control.

## Second continuation (main-thread implementation; qualification pending)

The matched v3 ABI separates anchor readiness, verified main-thread manager
setup, and final process readiness. Missing service does not activate
CoreMIDI; overlapping setup returns in-progress. The managed posting
transaction has bounded completion after enqueue, one-shot action ownership,
native transaction/phase checks and fail-closed abandonment. Native manager
registration/getters run on the OS main thread only; subsequent notification
callbacks maintain a bounded plain-value mirror keyed by exact ref/direction.
Mirror and ingress fences share the registration guard. Group updates
conservatively retire associated selections immediately, even if final
masks match. The owner reads copied values only. Cache/history loss is
diagnosed; a fresh main-thread observation may support explicit refresh,
never restore previous selection tokens. No managed dispatcher or caller
state is held by native infrastructure. Both actual macOS architectures
must qualify this implementation and the independent mutable fixture.
No new actual metadata qualification is claimed yet.

## Off-main notification delivery investigation

[Intel production PR job 157786913302](https://github.com/logiclrd/DQD.MIDI/actions/runs/51098472068/job/157786913302)
on `097cc02eb69e18ace710d4ee79dd2bacf8732b25` passed real ordinary
transport (378 assertions), offline (23), 12 repeated exact removals (46),
and all four dispatch error modes (6 each). Native raw ABI (56), anchor
(52), partial-start failure (14), policy (69) and protocol (466) passed.
Only metadata mode failed: the independent protocol-2 mutable endpoint
reported two blocks and enabled state even though registerFunctionBlocks
returned NO and no NSError. The consumer received a manager notification
on a non-main thread, invalidating history under the then-current code.
This is a real delivery-thread finding, not proof that off-main getters
are safe. ARM64 jobs were cancelled before execution on these runs.

The SDK says the local manager cache is updated on the actual OS main
thread; it does not promise the posting thread of NSNotificationCenter
notifications. With queue:nil the observer runs directly on that posting
thread. Instead of requesting mainQueue delivery (which may synchronously
wait for the queue) or calling dispatch_sync, the callback now copies
only the Foundation notification kind and opaque object identity and
retains a bounded Foundation notification envelope for subsequent main
access. No manager, block, or endpoint property is touched there. A
plain identity map copied from the main cache and backed by bounded
main-owned strong pins permits immediate exact endpoint/group retirement.
Unknown identity establishes the same temporary native reconciliation
barrier until resolved: inventory is nonauthoritative and read/send/open
cannot cross it. Known unrelated routes are not terminally retired.
A pending main phase cannot cause synchronous publication/refresh/create
to wait for the host's main thread: they return the existing
reconciliation-pending history diagnostic. No reverse callback, nested
main pump, polling, or process-retained dispatcher.

A single process-owned CFRunLoopSource in main common modes drains the
bounded inbox on verified actual main, with no manager getter under
native authority locks. Each notification contributes an exact ordered
fence; the current copied cache supplies actual final masks, never an
inferred intermediate state. Thus two notices with equal final masks
still fence the old selection before application drain. Envelope retains
are released on actual main (overflow balances the extra Foundation retain
on the posting thread while the original callback envelope is alive).
Cache/envelope disagreement, missing exact identity, excessive inbox or
unstable observation fails closed; a new trustworthy baseline and explicit
refresh can create new tokens. Strong pins prevent pointer reuse while a
plain identity is published. Worker uses only copied plain metadata.
Event bursts and changed native epochs are reconciled within bounded
work, not a private main-thread polling loop. Final real qualification
of this revised path is required.

The [Intel push job 157832561182](https://github.com/logiclrd/DQD.MIDI/actions/runs/51111444994/job/157832561182)
on `737b0e349e4f6c5927a462e1362dbc9978b81c4c` reproduced the
independent final removal race: OSStatus -50 from validation of an
enumerated parentless ref during removal. The PR Intel job passed the
same main suite and all 12 removal cycles. To handle a specifically
unstable enumeration without inventing history, preserve the native
dirty/admission gate and existing detailed journal, wait for matching
native lifecycle evidence, then retry reconciliation. A one-shot private
owner run-loop timer supplies a bounded one-second deadline only when
there is actual unstable-enumeration evidence. No regular timer, polling
or retry based on an equal final snapshot. If exact history does not
arrive, invalidate with the original diagnostic; no stale operations
cross the gate. Controlled tests cover positive matching history,
unrelated events, and deadline loss without rescanning.

The same push and [PR Intel job 157832611430](https://github.com/logiclrd/DQD.MIDI/actions/runs/51111460298/job/157832611430)
passed the 358-assertion controlled ingress suite and the actual ownership
overlap mode. Metadata mode progressed from the off-main failure to
"Contradictory UMP function-block metadata". Exact per-block diagnostics
(refs, ID, direction, first group, span, enable state and covered masks)
and independent producer-side block descriptions are added for the next
experiment. Do not treat this as evidence of correct useful metadata yet.

The additional qualification uses compile-time controlled port operations
in the same native open/reclaim state machines (pre-native cancel,
loss during create/connect, after-connect prepublication loss, output
acquisition, malformed capture, dispose failure without retry, retained
ticket and no-route observer recovery). The production table has no test
flag or runtime injection. A separate test executable compiled from the
same production backend counts real registrations, ports, routes and
callback tickets across 4 contexts and 200 opens against the independent
peer. Native provider ticket retention after disposal is measured, not
assumed zero. The actual managed consumer also overlaps read/send/close
and context disposal, and tests collectible managed caller unloading and
dispatcher collection. These tests are distinct from hosted production
dylib and ordinary public API exchange.

## Historical first continuation (blocked at second architectural gate)

The matched v2 ABI exposes an explicit process preparation entry. Negotiating
the table and an unprepared raw context creation perform no CoreMIDI call or
worker activation. Native preparation is serialized; concurrent creation
cannot use a partially prepared anchor. One independent Darwin loader
reference is acquired with `dladdr` and `dlopen` on the actual native image
before the worker starts. Following any first CoreMIDI activation that
reference is intentionally never released; no caller-controlled lease exists.
A private owner thread creates a CFRunLoopSource and the first client; a
source-perform sentinel establishes run-loop entry before readiness. A
permanent process anchor is not a logical context, nor is it a proof of
external-host compliance. Safe pre-activation failure can reclaim the
unstarted worker/image reference; post-activation failure is fail-closed
without disposing/recreating the last infrastructure. Source wakeups and
serialized stack-owned commands, not polling, drive the production worker.
The retained anchor holds no disposed logical context registrations, ports,
or caller data. The experimental UMP manager integration is disabled at the
checkpoint below; no main-thread metadata registration is made.

Each logical context has its own CoreMIDI client and common native authority.
The anchor fans copied notification facts into bounded per-context journals
under a registry and authority guard; native resource operations and scans
are performed outside those guards by the worker. Exact directional refs
are the native keys; UID/name are presentation only. Names are bounded UTF-8
with CFString scalar conversion; unknown property means absent, other
property/enum failures fail reconciliation. Parent/device/endpoint eligibility
notices and observed remove or ambiguous add retire immediately. Detailed
group updates conservatively retire affected endpoint group epochs; a final
query cannot reconstruct a group's intermediate disabled/re-enabled history.
Unexplained setup-only changes, unstable scans, missing lifecycle evidence
and control overflow fail closed via shared history invalidation/terminal.
Explicit refresh may establish new tokens after recoverable local history loss,
not revive old selections. Actual CoreMIDI batching and cross-process history
are required production qualification, **not yet claimed** by this design.

The backend uses protocol-1 UMP on exact group 0–15 routes, with dedicated
ports per generation, publication guard and two-/three-byte MIDI values.
Group addressability is 16-bit independent of support knowledge. The
experimental optional macOS 15 SDK manager implementation associated exact
directional refs; enabled blocks report positive support, explicit disabled
ranges report unsupported, uncovered complements remain unknown. The pure
mask derivation and group-fencing policy remain tested. **The manager
integration has been removed from the active backend at this blocked draft
checkpoint** because its documented main-thread contract conflicts with the
headless worker architecture. The active scan exposes unknown support, not
a positive B3 group-discovery qualification or an approved scope reduction.
Plain protocol-1 transport is not evidence of group0-only or all16 endpoint
support. See the second architectural gate below.

Per context: at most 64 observations, 64 route slots, 1024 complete messages
per input, 256 topology records and 256 ingress records. Worker registry
capacity is 64 simultaneous contexts. Per-process retained input closure
capacity is 4096, including provider-retained tickets. Each native block
captures an immutable generation/group and its own ticket holding only a weak
core reference. A live callback pins the core and uses the shared short guard
for borrowed event-list access and publication; late inactive tickets cannot
access a native port or a new generation. No per-message allocation or managed
callback. MIDIEventPacketNext and type-defined UMP widths preserve framing;
1024 packets/4096 words cap work per callback. Capture time is UPTIME_RAW
nanoseconds at block ingress, bracket checked against Stopwatch by managed
negotiation. Send constructs one immediate type-2 UMP and uses the exact
stored destination and port; native acceptance does not prove receipt or
incarnation. No retries or fallback. Port close/disconnect and logical client
disposal are outside callback locks; image/ticket retention protects against
late provider callbacks, not assumed native dispose quiescence. A failed port
disposal is not retried by normal maintenance; context client disposal is
attempted once, and failure to dispose a logical client fails the process
closed. Actual uninducible provider cleanup failures, long retention and
module teardown are not falsely claimed qualified.

### Current qualification ledger

- [50975562480](https://github.com/logiclrd/DQD.MIDI/actions/runs/50975562480)
  source `ee8872b34b32902be55a77c2179e92f17cfbaf95`: both native macOS
  architectures passed 52 isolated anchor fixture assertions (concurrent and
  repeated preparation, one stable client/worker identity, idle source count,
  loader reference release/reacquisition). This is not a production route test.
- [50975562476](https://github.com/logiclrd/DQD.MIDI/actions/runs/50975562476):
  actual library-first and serviced-prior-owner controls passed; the
  unsupported unserviced case again returned qualified 78 with both delayed
  pairs after resuming the prior loop on both hosts.
- [50976428151](https://github.com/logiclrd/DQD.MIDI/actions/runs/50976428151)
  source `1c64a49b6a367f39e36a552cd19584c56828faa9`: actual Intel/arm64
  production dylib built warnings-as-errors; Mach-O and @rpath install name,
  system dependencies and sole bootstrap export verified. 33 production raw
  ABI assertions on each architecture: v1/size rejection, distinct unprepared
  create, concurrent successful preparation and three legitimate authoritative
  empty inventories, explicit loader reference release/reacquisition and
  context recreation. 52 anchor and 452 portable codec assertions separately
  passed. No actual incoming/outgoing MIDI or live history established by
  this smoke.
- [50977104231](https://github.com/logiclrd/DQD.MIDI/actions/runs/50977104231),
  source `c59d214afceea9b2cee3749ef96c5233f2450007`: actual ordinary neutral
  .NET 10.0.16 consumer built on Intel and ARM64, preparation and initial
  contexts reached the real virtual peer Add. Both then timed out waiting for
  the exact new source (Intel ref 13070370; ARM64 8048674). The initial
  timeout printed a pre-wait diagnostic, so it is not evidence of the final
  snapshot status or absent native notifications. No production I/O passed.
  Subsequent independent native controls on both hosts established actual Add
  and Remove delivery and matching snapshots. Diagnostic product runs on
  source `fa308f46378e3e20caa4bfe9f600b2d7874ef0b2` isolated the defect to
  `MIDIEndpointGetEntity` returning -10842 on legitimate virtual endpoints.
- [50978318352](https://github.com/logiclrd/DQD.MIDI/actions/runs/50978318352),
  source `d5c65e3555cf0f6c8282c806afe2322126dd5aed`: on Intel and ARM64,
  separate native cross-process controls confirmed entity=0, -10842 with a
  successful exact-ref UID query. The production correction handles this
  combination as parentless, without treating arbitrary property failures
  as absence. Actual neutral .NET consumer passed duplicate labels/ref
  distinction, exact channel voice input/output at groups 0/3/15 (33 output
  words), timing brackets, Unicode rename, same-UID replacement with new refs,
  100 close/reopen cycles (200 opens), capture overload and unrelated route
  isolation. Both runs then failed creating a new context immediately after
  the fixture's final endpoint removals (OSStatus -50 validating a vanished
  ref); the overall jobs are **failed**, not a complete B3 pass. The fixture
  now waits on authoritative removal and separates main, rapid offline and
  optional metadata runs into fresh processes. No claim of reliable metadata
  discovery yet.
- [50978762496](https://github.com/logiclrd/DQD.MIDI/actions/runs/50978762496),
  source `7941d67114a38b90092745f02124717a84af3074`: ARM64 completed
  ordinary main (382 assertions) and rapid offline/online (27 assertions),
  including authoritative removals and post-last-context recreation.
  The metadata fixture printed UNAVAILABLE, not positive discovery. SDK
  `MIDIUMPCI.h` requires a single-byte manufacturer ID padded with
  **trailing** zeroes; corrected the fixture and added stage-specific
  diagnostics. Portable partial-group mask derivation was isolated and
  tested (466 combined codec/mask assertions locally).
- [50979157881](https://github.com/logiclrd/DQD.MIDI/actions/runs/50979157881)
  and [50979166034](https://github.com/logiclrd/DQD.MIDI/actions/runs/50979166034),
  source `fe49278d4dda7a17b7970840f5de58757ba42f91`: ARM64 passed main
  (382 assertions) and offline suite (27); Intel passed real traffic and
  200 generation opens but timed out on authoritative final removal in both
  runs. Intel offline suite passed 27 assertions. Both architectures' real
  mutable fixture initialized after correcting SysEx ID, then
  registerFunctionBlocks returned NO with no NSError. Metadata is
  UNEXERCISED, not passed. The actual SDK header printed in the logs exposes
  the additional architectural gate below. More detailed final-removal
  diagnostics and controlled reconciliation/isolated process metrics were
  added at checkpoint; qualification pending.
- [50979165632](https://github.com/logiclrd/DQD.MIDI/actions/runs/50979165632)
  common six-RID ABI/managed shim suite passed; Windows production
  [50979165570](https://github.com/logiclrd/DQD.MIDI/actions/runs/50979165570)
  and Linux [50979165466](https://github.com/logiclrd/DQD.MIDI/actions/runs/50979165466)
  passed native load/preparation checks (Linux service unavailable on hosted
  runners, no real I/O claimed). First-client characterization remained green
  [50979165569](https://github.com/logiclrd/DQD.MIDI/actions/runs/50979165569).
- Native controlled partial-activation failure (14 assertions) and
  capture-owner/parent/group/ingress policy (24 assertions) passed on both;
  these do not establish actual late callback or provider-side resource release.

On macOS build and test using:

```sh
cmake -S native/macos -B build-macos -DCMAKE_BUILD_TYPE=Release
cmake --build build-macos --config Release
ctest --test-dir build-macos -C Release --output-on-failure -V
python3 tests/macos/cross_process.py build-macos/cross_process_loader \
    build-macos/libcross_process_observer.dylib build-macos/macos_peer
dotnet build tests/macos/MacConsumer.csproj -c Release -o build-macos/consumer
cp build-macos/libDQD.MIDI.Native.dylib build-macos/consumer/
for mode in main offline metadata history ownership collectible wrong-thread throw late throw-after-post; do
    dotnet build-macos/consumer/MacConsumer.dll build-macos/macos_peer "$mode"
done
```

The independent peer is test-only, creates isolated virtual devices in a
separate process and uses the native word trace as an oracle; no production
helper process, physical output or unsolicited endpoint self-test.

## Prior-first-client compatibility gate

B3 requires authoritative notification history without an application pump.
Before implementing the production observer, we exercised the proposed
private, continuously serviced CFRunLoop with an independently owned prior
client, as well as the library-first control. Test-only
`tests/macos/first_client_gate.mm` installs a keepalive CFRunLoopSource and
waits for entry into the loop. There is no enumeration-based history inference,
periodic poll or main-thread pump. A separate peer client creates one isolated
protocol-1 source and destination; the trace waits for the exact Add and Remove
refs, with 5-second deadlines, checking independent enumeration before and
after removal. In the deliberately unserviced case, after the two deadlines
the prior owner's loop is serviced as a distinguishing positive control.
No physical destination is used or MIDI event sent. Only test-created virtual
endpoints are disposed; the clients are left alive until process exit.

[CI 50970966998](https://github.com/logiclrd/DQD.MIDI/actions/runs/50970966998)
tested head `2d6aa8db281754bc711bf285f0c797d1d54b16b3` (PR merge checkout
`d2f8952b5558482ab0b8d861b33c516ab5736ce8`), with native Mach-O arm64 and
x86_64 executables; both macOS 15.8.3 build 24H241, Darwin 24.6.0, SDK 15.5,
Apple clang 17.0.0 (clang-1700.0.13.5), provisional deployment target 11.0.
Warnings-as-errors build succeeded on both. This is a native-only test; no
.NET runtime or Stopwatch measurement is asserted.

| Scenario | ARM64 | Intel |
| --- | --- | --- |
| Library-style observer first, private loop serviced | 2 Add and 2 Remove, observer-owner thread (6164), exit 0 | 2 Add and 2 Remove, observer-owner thread (16323), exit 0 |
| External client first, its separate loop serviced | 2 Add and 2 Remove, external-owner thread (6207), exit 0 | 2 Add and 2 Remove, external-owner thread (16368), exit 0 |
| External client first, its loop deliberately unserviced; observer loop serviced | 0 Add, 0 Remove within separate 5-second waits; both records of each kind subsequently delivered on external-owner thread (6222) on servicing; exit 78 | same; subsequently delivered on external-owner thread (16408); exit 78 |

All CoreMIDI client/virtual-endpoint creation and endpoint disposal statuses
were zero, and both fixtures were enumerated while present and absent after
disposal, even when the observer received **no** detailed notifications.
No trace overflow or malformed notification was reported. Exact refs:
ARM64 4931626/4931627; Intel 17186858/17186859 in the unserviced scenario.
This is a deliberately blocked architectural gate, not a flaky test or
unavailable provider. The historical workflow failed when any scenario failed, including
exit 78 (prior external initialization incompatibility). The detailed
notifications arrived promptly when the external loop started; hence even
the apparent authoritative empty/final snapshot would conceal the transient
incarnations while it was unserviced.

The results corroborate the historical first-client run-loop dependency;
the current [MIDINotifyBlock](https://developer.apple.com/documentation/coremidi/midinotifyblock)
thread-safety wording does not establish independent delivery. The
[MIDIClientCreate](https://developer.apple.com/documentation/coremidi/midiclientcreate(_:_:_:_:))
callback contract also involves a run loop. No supported public API was
identified to discover the prior first client's run loop, establish that it
is serviced, or transfer notification ownership. These experiments cannot
prove that no alternative exists. A finite startup liveness check would
not guarantee future servicing; no probe endpoint is authorized in production.
A second client, private loop, successful enumeration or absence of errors
cannot establish trustworthy history in this configuration.

**Escalated to Arc Direction before selecting availability semantics.**
Options include an expressly ratified process-initialization precondition
(first CoreMIDI initialization through DQD.MIDI, or independently guaranteed
servicing of a prior first-client loop), with no claim of runtime detection;
or an isolated native helper process with an IPC/lifetime architecture that
would itself need specification and qualification. No polling substitute,
implicit host pump requirement, public contract modification, or native
server manipulation has been implemented.

## Second architectural gate — UMP metadata cache main-thread dependency

The actual macOS 15.5 SDK header `CoreMIDI/MIDIUMPEndpointManager.h` in
[Intel job 157382808313](https://github.com/logiclrd/DQD.MIDI/actions/runs/50979157881/job/157382808313)
says the local cache is updated on the client process main thread and that
all manager interaction should occur on that thread. This is an explicit SDK
contract, independently of whether an off-main getter might happen to work.
The continuation's supported application may have a completely unpumped main
thread. Private first-client CFRunLoop ownership does not establish progress
of the main-thread cache. Synchronously dispatching to the main thread can
deadlock an ordinary caller; servicing a private CFRunLoop is not a
substitute for that cache's documented thread. No alternate supported API
with reliable directional function-block history has yet been established.

The attempted fixture is isolated and main-thread serviced in its own
process. Initially its malformed one-byte SysEx ID prevented creation; after
correcting trailing zero padding, its endpoint and both blocks initialized,
but registerFunctionBlocks returned NO without NSError on both architectures.
Thus **no actual metadata update/history experiment succeeded**; we do not
claim a measured lack of notifications in all unpumped hosts or impossibility
of other documented means. The off-main experimental implementation in
`fe49278d4dda7a17b7970840f5de58757ba42f91` is preserved in Git history, not
enabled in the blocked draft. The pure directional mask and native ingress
policy remain available. The library has not acquired an application/UI pump
requirement or relaxed B3 group-history acceptance. Escalate to Arc Direction
before choosing an alternative source or intentionally limiting capabilities.

## SDK group metadata investigation (historical declarations and experiment)

Both CI SDKs expose the macOS 15.0-gated `MIDIUMPEndpointManager`,
`MIDIUMPEndpoint` and `MIDIUMPFunctionBlock` types. The manager exposes
`UMPEndpoints` and endpoint add/remove/update and function-block update
notifications. Endpoint objects expose exact `MIDISource` and
`MIDIDestination` refs, `MIDIProtocol`, `supportedMIDIProtocols`,
`hasStaticFunctionBlocks` and `functionBlocks`. Function blocks expose
`direction`, `firstGroup`, `totalGroupsSpanned` and `isEnabled`.
The headers describe a discovered cache of MIDI 2.0 subsystem information,
not necessarily complete knowledge of all MIDI 1.0 directional endpoints.
These APIs are candidate optional inputs, not sufficient evidence of
completeness or authoritative event history across both endpoint classes.
They cannot simply replace CoreMIDI add/remove notifications for arbitrary
legacy routes. Runtime discovery, direction orientation, updates, completeness
and weak availability remain unqualified; do not raise the transport floor.

## Portable protocol work

Independent of the gate, a provisional portable protocol-1 UMP codec
(`native/macos/protocol.hpp`) with literal word/byte tests
(`tests/macos/protocol_tests.cpp`) was written while CI was running.
It handles all channel-voice families and group-specific selection; rejects
invalid payload padding, reserved/truncated framing and unexpected MIDI 2
channel voice; skips supported-width non-channel messages. It does not yet
traverse native event lists or publish/capture in a production backend.
Local Linux compiler tests passed 452 assertions with -Wall -Wextra -Werror
and again with ASan/UBSan (leak detection disabled). Not a native I/O result.

## Reproduce

On macOS, in a disposable process with the native service enabled:
```sh
xcrun --sdk macosx clang++ -std=c++17 -Wall -Wextra -Werror -O2 -fblocks \
    -mmacosx-version-min=11.0 tests/macos/first_client_gate.mm \
    -framework CoreMIDI -framework CoreFoundation -o /tmp/b3-first-client
python3 - <<'PY'
import subprocess
for mode in ('library-first', 'external-serviced', 'external-unserviced'):
    try:
        print(mode, subprocess.run(['/tmp/b3-first-client', mode], timeout=60).returncode)
    except subprocess.TimeoutExpired:
        print(mode, 'timeout')
PY
```
Historical evidence: 0, 0, 78; exit 78 represented the failed
architectural gate on the original checkpoint. In the continuation it is an
explicitly excluded-host characterization only when resumed-loop delivery passes. Status 77 means infrastructure unavailable;
other nonzero values or timeout require investigation.

Portable codec:
```sh
c++ -std=c++17 -Wall -Wextra -Werror -Inative/include tests/macos/protocol_tests.cpp -o /tmp/b3-protocol
/tmp/b3-protocol
```

At the original checkpoint all production B3-T1–T11 coverage remained outstanding.
See the continuation ledger above for newer, separately classified evidence. The native
prerequisite experiment qualifies only the specific first-client scenarios,
not the production API or any universal provider behavior.


## Third continuation: actual SDK unknown directional value

Intel production [job 157842346303](https://github.com/logiclrd/DQD.MIDI/actions/runs/51114221226/job/157842346303)
compiled with warnings as errors, passed controlled native policy 432 assertions,
ordinary main 378, offline 23, history 46, ownership 156, collectible 9, and all
four dispatch-failure cases (6 each). The native resource-count scenario
returned DM_STALE without a diagnostic identifying the specific operation;
the scenario now awaits authoritative exact selections and prints operation,
line and publication terminal/epoch on failure. It has not passed yet.

The mutable fixture local block ID 1: direction=1, first=3, span=1, enabled=1;
local block ID 2: direction=2, first=5, span=1, enabled=1. The consumer cache
reported the same exact endpoint pair and block ID 1 as direction=0, first=3,
span=1, enabled=1. The SDK defines direction 0 as Unknown, not Input or Output.
Handle this explicit incomplete fact as unknown for its range in both
directions, without losing disjoint valid directional range knowledge or
inventing a direction from protocol/label/UI hint. Overlapping explicit
contradictory known claims and invalid ranges remain faults. A silent change
in previously observed directional knowledge without a corresponding event
invalidates history; a notified change retires prior affected epochs. This
is not a waiver of actual metadata qualification: the independent virtual
provider must still advertise actual directional groups and allow real
disable/restore. Use named SDK direction and UI hint constants and try an
explicit post-registration block reconfiguration (away, then back) if
initial observed direction remains unknown. The test still fails if the
actual cache never establishes confirmed directional groups.

## Independent user qualification and fourth continuation

At 56e9fc7 the user's Intel macOS 15.7.2/.NET 10.0.5 run returned
1639 assertions, four contexts, 100 input + 100 output opens, zero
registered/port/route counts after each teardown, peak one callback
ticket and zero after bounded idle. This is a real positive T7/T9 result.
The user's separate dynamic metadata run reproduced the provider problem:
the mutable producer's directional blocks were enabled; both documented
post-registration reconfigurations returned success, but the independent
consumer cache remained authoritative with input group 5 and output group
3 Unknown. No known-direction claim was made. On the same checkpoint the
two actual Intel CI consumer runs ([PR](https://github.com/logiclrd/DQD.MIDI/actions/runs/51116220918/job/157849445161)
and [push](https://github.com/logiclrd/DQD.MIDI/actions/runs/51116206876/job/157849388602))
passed main 378, offline 23, history 46, ownership 154/156, collectible 9,
dispatch failure modes 6 each, and native controlled policy 434. They
reproduced Unknown after reconfiguration. Resource-count runs also had
real intermittent failures (one publication terminal DM_ROUTE_LOST during
a valid reconciliation, one non-close terminal on close), so the user's
pass is not a blanket CI pass. A preceding Intel CI resource count
[157842290127](https://github.com/logiclrd/DQD.MIDI/actions/runs/51114206698/job/157842290127)
also passed with 1639 assertions and the same ticket/count profile.

An independent [MIDI2Kit report](https://midi2kit.dev/blog/2026-03-31-midi2-journey-08-macos15-new-apis)
describes similar generic errors on macOS 15 and a narrow successful
static bidirectional configuration on macOS 26.4. This is an external
lead, not qualification or an Apple-confirmed defect. Add a separate
static bidirectional fixture using those documented SDK parameters,
qualifying known group 3 in both exact directions, uncovered group 5
Unknown, endpoint removal and restoration if actually available. Keep
the original non-static differing directional groups and mutable-block
disable/restore test strict. If both advertised directions are actually
Unknown, continue testing real update/retirement/restore history and
Unknown addressability, then still fail known-direction qualification.
No inferred direction from local producer values or hints. The new raw
cache observer does not load DQD.MIDI; separately records the system
manager's raw block getters on its true main thread with both an existing
cache (before the provider is created) and a fresh cache. Raw observation
exit success is explicitly not a group capability pass. Add macOS 26
Intel/ARM64 PR/manual runner candidates, retaining both macOS 15
architectures and all existing tests. The new tests need actual execution.

Production open completion now distinguishes a pending unrelated
reconciliation from selection loss: after successful native create or
connect, an unpublished reservation cannot be published while dirty, but
it need not be retired solely for an unrelated event. Input create can
retain exactly one unconnected port/ticket and defer connect until the
owner reconciles the exact still-live reservation; publication remains
gated by dirty/metadata/history barriers. Exact loss/cancel while deferred
reclaims without connecting. Controlled injected label notices during
input create, connect, output create, and intervening removal exercise
this distinction. Count-change race evidence must match the enumerated
direction. Native resource fixture starts with registered context before
independent peer publishes its endpoints, awaits detailed exact Add
notices and authoritative selections, and prints bounded test-only
native ingress history and operation/terminal details on failure. No
automatic retry or suppression of real terminal events.

First actual fourth-continuation Intel [job 157882603108](https://github.com/logiclrd/DQD.MIDI/actions/runs/51125649047/job/157882603108):
warnings-as-errors build, controlled native policy **471 assertions**, raw
provider observation, and actual resource-count **1657 assertions** passed
(200 opens, all resource counts zero, peak ticket=1, idle=0). Main 378,
offline 23, removal history 46, ownership 155, collectible 9 and four
dispatch failures 6 each passed. Raw Apple-only preexisting and freshly
initialized caches both showed direction=0 for dynamic blocks 1 and 2
(actual local direction 1 and 2), and for the one static block (local
direction=3). The exact raw getters still returned first group, span,
enabled, and UI hints; DQD.MIDI was not loaded in either raw process.
Static actual support also remained Unknown. On the dynamic test, local
disable returned success and local enabled=0, but actual managed
retirement/updated cache did not occur within the bounded observation.
Termination of the unknown route was not claimed, and the test did
not pass. Extend the raw observer with actual-main cache snapshots and
aggregate notification delivery counters across reconfigure, disable,
enable, static endpoint drop/restore; separately reinitialize a cold raw
cache after disable/restore to distinguish a cache update without local
notification from a change never published by the producer. The raw
observer still does not access Objective-C manager objects from the
notification posting thread or claim successful group qualification from
an incomplete observation. New macOS 26 jobs are queued, not inferred
success or failure. No production behavior changes in this particular
diagnostic refinement.

## Fifth continuation — real provider discovery versus observed update history

At diagnostic-only head `6772e0be5105c53e88590e7524dc140d5fa58ec0`,
the independent raw observer (no DQD.MIDI loaded) and ordinary managed
consumer confirmed the following on both Intel and ARM64 hosted targets:

| Actual provider | Raw initial manager (preexisting) | Actual DQD group knowledge | Raw mutation behavior |
| --- | --- | --- | --- |
| macOS 15.8.3 | Dynamic blocks direction 0; static direction 0 | Unknown | No block-update, no changed group range or enabled flag in either live or newly initialized cache |
| macOS 26.7.3 | Dynamic directions 1/2 at groups 3/5; static direction 3 at group 3 | Supported on local Output3/Input5, static Input3/Output3 | Preexisting observer retains original range/enabled; no block-update. Additional freshly initialized managers did not expose the endpoint during bounded observation |

The user's independent Intel macOS 15.7.2 raw trace agrees with both 15
hosted architectures: local reconfiguration 3/5 -> 4/6 -> 3/5 and
block enable 1 -> 0 -> 1 succeeded locally; both live and freshly
initialized raw caches retained direction 0, first 3/5, enabled 1.
The preexisting observer had add=1, endpoint-update=1, block-update=0
through all dynamic mutations; the second observer had no deliveries.
For the static endpoint, local disable and restore succeeded, but
raw refs remained present and block enabled remained 1. The preexisting
observer's endpoint-update count progressed 1 -> 2 -> 3; no remove or
block-update notice. The same static endpoint-update pattern occurred
on both hosted 15 and 26 architectures. Totals are aggregate counts,
not independently correlated to a specific endpoint; actual DQD static
test on 26 additionally logged exact source and destination upserts.
The raw observation does not prove native topology removal or physical
delivery, and the fresh manager's absent endpoint on 26 does not prove
the old provider state was published or removed.

Actual current-head PR jobs:
[15 Intel](https://github.com/logiclrd/DQD.MIDI/actions/runs/51126873412/job/157886890153),
[15 ARM64](https://github.com/logiclrd/DQD.MIDI/actions/runs/51126873412/job/157886890257),
[26 Intel](https://github.com/logiclrd/DQD.MIDI/actions/runs/51126873412/job/157886889558),
[26 ARM64](https://github.com/logiclrd/DQD.MIDI/actions/runs/51126873412/job/157886890134).
All four built with warnings as errors and passed native anchor 52,
portable UMP 470, raw ABI 56, partial activation 14, controlled native
471, cross-process history and real resource counts (respectively
1662, 1652, 1705, 1668 assertions; 200 opens each, zero registered
contexts/ports/routes after each teardown and peak callback ticket 1,
idle 0). Public main (378), offline (23), history (46), ownership
(155/156), collectible (9), four dispatch failures (6 each) passed.
All four strict provider transition tests failed; macOS 26 both had
positive real initial directional and static known discovery before
dynamic disable ingress timeout and static source/destination removal
timeout. Prior 26 Intel resource failure is retained as historical
failure; current diagnostic-only source executed successfully.
At this head Windows/Linux production PR passed, common five RIDs and
Intel first-client passed; ARM64 macOS common/first-client cancelled,
not executed failures. Prior common all six passed before the
diagnostic-only commits.

Qualification now separates `metadata-discovery` (requires real
directional knowledge on the observed 26 provider; 15 Unknown is
explicitly not known discovery) and `metadata-notice` (real static
endpoint notification fences old routes before application change
drain, preserves unrelated route, rejects stale reopen, waits for
actual restoration upserts, opens fresh selections, and exercises a
second notice). A provider that genuinely removes the refs is also
allowed by the notice test. This test is not evidence of actual
mutable block-state change or proof that disable removed the native
endpoint. The two original strict modes `metadata` and
`metadata-static` remain separate visible CI failures if their actual
state-transition prerequisites cannot be observed. The new tests are
automated; no further manual hardware/virtual mutation reruns required.
No production change here, no inferred direction from UI hints,
polling, active discovery, or invented loss/restoration. Actual
dynamic capability changes remain controlled-policy coverage and
a documented provider limitation pending Arc Direction disposition;
do not describe the strict provider modes as passed.


## Sixth continuation — accepted provider limitations and granular recovery

User ratification, following Arc Direction: stop testing virtual Function
Block mutations in the hope of publication. Regard unavailable virtual
provider state changes as accepted documented limitations. Permit an
individual enumerated endpoint whose required property query fails
(including hard errors other than -50) to be omitted, exactly as a file
can disappear between directory enumeration and access. Preserve
independently validated endpoints and give the consumer a fresh retry.

At `f065fd3e896bf7d3766ceedb885eba79f38e08db`, actual
[15 Intel](https://github.com/logiclrd/DQD.MIDI/actions/runs/51192871541/job/158116151270),
[26 Intel](https://github.com/logiclrd/DQD.MIDI/actions/runs/51192871541/job/158116151248)
and [26 ARM64](https://github.com/logiclrd/DQD.MIDI/actions/runs/51192871541/job/158116151375)
ran the new test modes. Discovery was successful (Unknown/addressability
on 15; positive direction on 26), and all three observed real GroupLost
on both static endpoint routes, with unrelated route surviving. 15 Intel
and 26 ARM64 completed actual restore/reopen and second-notice checks.
Their final context recreation failed on -50 querying the disappeared
virtual source after provider exit; 26 Intel discovery failed at the
same final recreation and notice mode failed on an unmatched sibling
disappearance during cleanup. No false test pass: those overall ordinary
consumer modes failed, distinctly from the already accepted strict
provider mutation failures. Other ordinary consumer modes and actual
resource checks passed in each executed job (1653,1648,1665 assertions
respectively); 15 ARM64 canceled before execution.

The current implementation changes the local observation policy:

- Required per-endpoint/ancestor query failure excludes that ref only.
  No literal zero-ref or changing count/duplicate-list case is mistaken
  for a stable full list; those still have bounded whole-list
  reconciliation. If an exact failed observation exists in any active
  context, native ingress fences it (retaining native status) before a
  later successful query can issue a new presence. A stable scan with
  hard omissions may return an authoritative inventory of the validated
  endpoints with a nonfatal observer diagnostic on the first omission.
  The terminal for the affected previously observed route includes the
  error; other routes stay live. A new successful observation cannot
  resurrect a retired selection. Unnotified definite disappearance or
  parent change retires that exact presence; fresh appearance gets fresh
  tokens. Setup-only same final snapshots without exact evidence and
  genuinely unassociated history loss remain explicitly nonauthoritative.
- Raw CoreMIDI endpoints determine presence. UMP manager omission/removal
  or changed masks are local group knowledge boundaries, not proof of
  native endpoint removal. Reconcile observed changes even without a
  matching function-block notification: affected group epochs retire,
  absent/blocked associations expose Unknown, unaffected endpoints stay
  live. Known native removal prevents a lagging manager cache from
  authorizing the removed ref; once native reappearance or absence is
  observed, the fresh raw selection may be attempted as Unknown, not
  with stale masks from the old epoch.
- Explicit Refresh on actual OS main performs a fresh Apple cache read
  within the bounded native journal protocol before native inventory
  reconciliation. Existing main-source work can be drained inline; no
  nested loop, dispatcher wait, retained caller or periodic polling.
  Off-main Refresh uses the copied mirror when valid; invalid mirror
  requests one native main-loop recovery and reports HistoryLost until
  retried. Actual main TryCreate can repair an invalid or pending mirror
  before building the initial native inventory. Explicit Refresh can also
  abandon a whole-list history uncertainty and build a fresh baseline
  without waiting for missing lifecycle detail. New context/Refresh do
  not resurrect terminal connections, and do not force system-wide
  CoreMIDI rediscovery when Apple has not published a mutation.
- The strict historical diagnostic modes and raw probe remain available
  explicitly for future providers, but no longer execute as required CI
  on the tested virtual provider. Ordinary required discovery has no
  function-block mutation experiment. Actual metadata notification
  retirement, stale guards, restore/reopen, fresh main-thread cache
  refresh, ordinary native transport and lifecycle remain required.
  No blanket continue-on-error for ordinary consumer failures.

This is a deliberate narrow exception to the earlier specification's
virtual-provider transition requirement, not a general all-Unknown
implementation or a waiver of real basic MIDI reliability. Hardware,
older-OS breadth, uninducible native faults and nonobservable provider
history remain explicit deferrals. User needs no further hardware or
function-block mutation tests. Current expanded controlled/actual
qualification is automated; macOS build/execution awaits hosted CI.

## Initial CoreMIDI client activation: OSStatus -304 (investigation)

At `e72cebab5274c6d41d9fbe995dff5f6982502fd6`, the
[26 Intel cross-process observer](https://github.com/logiclrd/DQD.MIDI/actions/runs/51203389205/job/158151793056)
failed before READY with `ERROR preparation -304`. This fixture has
no initialization hook; in the anchor the only OSStatus-valued failure
in this preparation path is the first `MIDIClientCreateWithBlock`.
The old fixture omitted the error domain and diagnostic text, so these
are now printed explicitly. Ordinary activation failure is retained
unless the tightly scoped initial-client retry below succeeds.

The [coremidi-rs validation notes](https://docs.rs/coremidi-rs/latest/coremidi/)
describe a last-client/MIDIServer-exit race and persistent same-process
-304. This is a useful independent hypothesis, not yet a reproduced
DQD.MIDI recovery result or proof of the native cause. A bounded
independent raw native probe deliberately holds and terminates the
last *test* client and arms a new process before release, varying
overlap and delays after process exit. It creates block clients on an
owner thread with a CFRunLoop, and never loads the product, creates
endpoints, kills MIDIServer, or disposes/recreates a successful client.
An external CoreMIDI client may prevent the actual last-client race.
On a zero-handle initial -304 only, it tries again in that **same
process**, after 25, 50, 100, 200, 400 and 800 ms. Other statuses, an
ambiguous nonzero handle on failure, and a zero handle on success fail
without further attempts. It prints operation, OSStatus code, client
handle, attempt index, elapsed time and PID. Exhaustion is followed
by exactly one separate fresh-process control (after 800 ms settling);
the control must succeed on its first call. This is characterization,
not an ordinary qualification test made to pass by retrying.

Run on an isolated Mac (no other MIDI applications needed):

```sh
cmake -S native/macos -B build-macos -DCMAKE_BUILD_TYPE=Release
cmake --build build-macos --config Release --target client_start_race client_start_retry_tests
build-macos/client_start_retry_tests
python3 tests/macos/client_start_race_tests.py
python3 tests/macos/client_start_race.py build-macos/client_start_race --cycles 80 --seconds 90
```

The probe ran in hosted qualification during investigation; further
actual churn is manual/explicit workflow-dispatch characterization
rather than ordinary required transport CI. Its portable shared policy
and diagnostic harness tests remain required. Results distinguish
`OBSERVED_INLINE_RECOVERY`, `OBSERVED_INLINE_EXHAUSTION_FRESH_PROCESS_SUCCESS`,
and `NO_REPRODUCTION` (not evidence of recovery). A different error,
timeout or failed fresh control is a real diagnostic failure.

At `7812e6bf7e2178b7b6537d5dc583db21a5a5cdda`, both macOS 15
[Intel](https://github.com/logiclrd/DQD.MIDI/actions/runs/51212150640/job/158181227539)
and [ARM64](https://github.com/logiclrd/DQD.MIDI/actions/runs/51212150640/job/158181227957)
passed ordinary transport and all 160 raw client creations each
without -304. The user's Intel 15.7.2 VMware/OpenCore GUI guest
also reported NO_REPRODUCTION, including 636 cycles in an extended
run. Successful calls occasionally took ~5.5–5.9 seconds in all
three environments; the daemon lifecycle was not measured.
[26 Intel](https://github.com/logiclrd/DQD.MIDI/actions/runs/51212150640/job/158181228111)
passed ordinary transport but failed raw churn on initial OSStatus
-2, zero handle, after 30 completed cycles. It correctly did not
retry this unrelated error. This is genuine diagnostic failure,
not an ordinary transport failure, and not evidence that -304 is
recoverable or unrecoverable in the same process.

User-authorized pragmatic decision: production now shares the exact
bounded retry policy with the probe, despite inconclusive real -304
reproduction. Only initial `MIDIClientCreateWithBlock` returning
-304 with zero client ref is retried, using the six delays above
(1,575 ms total explicit waiting, plus native-call durations).
The owner thread and permanently pinned module are unchanged;
each attempt uses a zero-initialized out-ref, and the first
successful nonzero ref proceeds to normal initialization exactly
once. Failure with a nonzero ref is not retried or disposed, even
on -304. A zero ref on success is still a hard failure. Unrelated
errors and exhausted retries preserve the final native OSStatus,
operation, attempt count and reason; preparation remains failed
and cached for process lifetime. No later call, manager or
context operation is retried, and no automatic subprocess restart
or CI failure suppression is implemented. The shared policy is
deterministically qualified; actual recovery effectiveness remains
a documented provider-dependent unknown. If all attempts fail,
the consuming application must handle initialization failure;
retrying in another process may be necessary.
