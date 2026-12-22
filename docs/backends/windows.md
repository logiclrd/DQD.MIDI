# Windows classic WinRT MIDI transport (B2 production implementation)

**Qualification status:** actual x64 and ARM64 native builds and neutral,
unpackaged activation have passed on Windows Server 2025 (26100) and Windows
11 ARM64 (26200), respectively, with .NET 10.0.16, Windows SDK 10.0.26100.0
and MSVC 19.52.37032. Portable policy tests passed on the Linux x64 executor
(1,268 assertions), as did the common native ABI regression (14,270 assertions).
All six common contract RIDs and Linux x64/ARM64 build/load/codec CI passed;
no new actual ALSA exchange on CI (sequencer unavailable).

**Real Windows x64 desktop qualification:** commit `34e283809c09d750ca12c019da1024b0fdfb9e43`,
Windows 10 build 19045, .NET 10.0.16, unpackaged status 15700, QPC frequency
10 MHz, isolated loopMIDI fixtures (provider version not reported).
The ordinary consumer completed 1,380 assertions and the separate test-only
native fault executable completed 224. Both exact WinRT directional IDs were
reused after removal and recreation; fresh selection worked, old input/output
holders and tokens remained fenced, held topology history contained removal
and upsert for both directions, and B remained operational. Actual all-seven
family independent input/output and asymmetric/time/overload cases passed.
100 open/receive/close cycles took 233 ms, process handles 412 to 402 and
threads 39 to 39 (process measurements, not proof of provider resource
quiescence). Native fault tests passed actual watcher stop/reobserver, real
receive callback paused across close, and real asynchronous issue/result
boundaries with controlled null/mismatch/HRESULT, retirement, cancellation and
shutdown. Injected cases are not observed OS errors or real overlapping
provider loss. Owner was actual MTA and acknowledged Stopped for both watchers;
provider-held ticket count reached zero at final process checkpoint.

**Remaining automated issue:** ARM64 native fault CTest on workflow
[50955992978](https://github.com/logiclrd/DQD.MIDI/actions/runs/50955992978)
segfaulted once after successful build and policy tests, before the buffered
test executable emitted any checkpoint. Previous ARM64 qualification passed;
the failure is unexplained, not classified as runner-only. Test-only immediate
phase logging, Windows Application Error/WER diagnostics and three CI
iterations (stop on failure) are added to investigate recurrence. No
production backend change is made based on an unlocalized crash.

## Architecture and deployment

- The neutral .NET 10 library and private C ABI v1 are unchanged. Windows builds
  `DQD.MIDI.Native.dll` for x64 and ARM64; CMake uses MSVC C++20 and the
  Windows SDK's C++/WinRT projection and default ABI headers. The sole production
  export is `dqd_midi_get_api`; table flag zero; no WinMM or managed Windows
  projection in the backend. The standalone test consumer uses WinMM only
  as an independent virtual-fixture byte oracle.
- Link the static MSVC CRT, Windows Runtime system infrastructure and SDK
  Windows app-contract import library. The build script logs actual SDK/MSC
  versions, PE machine, import DLLs and exports. Consumers should not require
  Visual Studio or SDK. The intended qualification baseline is the user's
  Windows 10 build 19045 and supported Windows 11/Server runners; the APIs
  themselves date to Windows 10, but no earlier OS or packaging claim is made
  without actual evidence.
- Each context owns one worker explicitly initialized by
  `RoInitialize(RO_INIT_MULTITHREADED)`; both success return codes balance with
  `RoUninitialize`. No initialization on caller or managed assembly load.
  All port and watcher management occurs on the owner; callback argument
  inspection occurs in the native WinRT delivery callback, not the consumer.
  Native async completion only wakes the owner; the owner never blocks for
  an async result in its own completion handler or requires a UI pump.
- Do not use C++/WinRT's static class helpers (including the Buffer constructor)
  which use a module-global activation factory cache. Native CI exposed an
  intermittent ARM64 access violation creating the next context after partial
  startup cleanup. This matches the [documented cached-factory lifetime failure
  in native consumer DLLs](https://devblogs.microsoft.com/oldnewthing/20211105-00/?p=105878/).
  Acquire exact statics/factory interfaces with RoGetActivationFactory and
  retain them solely in a worker-local OwnerFactories object, destroyed before
  balancing RoUninitialize. No global cache to clear concurrently, no retained
  MTA usage cookie, no changes to the ratified image-only pin policy.
- **Ratified module residency exception:** before registering any native delegate
  the DLL pins its own image using `GetModuleHandleExW(FROM_ADDRESS | PIN)`.
  It stays loaded for process lifetime (including collectible managed
  contexts). This protects late delegate invocation and final COM release
  code, not user state. Each context still tears down workers, ports,
  operations and watcher registrations. Delegate closures keep a bounded
  ticket with a weak reference to a separately allocated state core and an
  immutable epoch/generation, never a raw context or reusable route slot.
  No global context, port, worker or application callback is retained.
  Provider-held tickets count against a process-wide explicit cap of 4096;
  a provider failing to release ownership is not treated as normal operation
  or hidden by unlimited new tickets.

## Identity, observation and delivery

Two exact selectors (input and output) drive direction-specific DeviceInterface
watchers. Register Added, Updated, Removed, EnumerationCompleted and Stopped
before Start. Initial inventory becomes authoritative only after both
enumerations and outstanding ingress finish. Full ordinal UTF-16 interface ID
plus direction is mapped to a bounded monotonic nonzero key; labels are
UTF-8 with a unique session-local prefix, not identity. Disabled observations
remain in the bounded mapping but are not selectable. An Updated property
bag is a delta; use InterfaceEnabled and ItemNameDisplay only when present.
Duplicate Add retires the old presence before new observation; unmatched
events and overlapping same-watcher callbacks invalidate history rather
than guessing chronology. Group 0 is the only addressable/confirmed group.

A callback sets its direction-specific ingress fence under the common core
mutex before it resolves properties. Pending issue, publication, new send
and read wait or defer behind that fence; observed loss retires affected
routes, clears data and prevents publication before the callback returns.
The mutex linearizes common revision and route state, not OS physical event
order. Simultaneous direction callbacks have no global physical chronology.
A snapshot during ingress is the last reconciled observation; its selections
cannot be used to evade a pending ingress fence. Unexpected Stopped,
history/control capacity loss and observation errors invalidate the context's
authority and all affected routes. Refresh checks current watcher authority
and preserves existing queued changes; recovery after history loss stops old
watchers, advances the epoch and builds a new authoritative history with fresh
presences. A late old watcher cannot mutate new history. No auto-reopen.

An open reserves a common generation and exact ID, checks selection again
just before issuing FromIdAsync, polls bounded outstanding operations with
independent completion notifications (no detached thread per open), verifies
non-null returned object and DeviceId, installs a generation-specific input
handler and then enables guarded publication. Native issue and send have a
guarded in-flight boundary but are not atomic OS compare-and-open. In P1,
stale **new** open before observable same-ID loss was demonstrated with actual
replacement delivery. This pre-observation window remains; matching
DeviceId is not proof of physical incarnation. No actual retargeting of an
already-open object has been established. The exact output COM port object
is retained for SendBuffer; no ID lookup/resend on send. A normal return
only means OS acceptance. The SendBuffer-specific documented RO_E_CLOSED
means loss of that route; preserve its HRESULT. Other operation errors are
not globally reclassified as loss. WinRT status without HRESULT and local
null/mismatch outcomes remain explicit local diagnostics.

Receive stamps QueryPerformanceCounter at native handler entry and copies
exact RawData after length/byte validation. Two-byte C/D and three-byte
other channel voice values are not reconstructed. Valid unsupported system
frames are ignored; malformed channel data or capture error retires the
generation. No borrowed buffer survives callback. Capture is guard/enqueue
order, not timestamp sort or claim of OS concurrent callback order. No
application callback/prefetch or per-message heap ownership in our fixed ring
(the projection/provider may allocate). Input ring is 1024 records per
generation; 256 control changes, 64 exact observations (including disabled),
64 route slots and the common 64 public activity waits. Strings are capped at
8192 UTF-16 units; labels safely truncate at the ABI byte capacity.
Overflow retires route or invalidates history explicitly. No provider-side
loss detection is claimed when WinRT offers no indication.

## Shutdown and unresolved provider behavior

Owner reclaims terminal port objects independently of managed data/topology
drain. Retire under guard first; revoked handlers still safely reject
provisional, released or terminal generations. Pending operation cancellation
requests native Cancel, handles completion/status/error and explicitly closes
any returned candidate. Watcher Stop and acknowledgment/revocation occur
outside the state lock; old epoch fenced before revoke. Documented
DeviceWatcher Stopped semantics do not guarantee MIDI handler revocation
quiescence. DLL residency plus weak generation tickets is intended to make
late handlers safe even after context destruction. The controlled x64 callback-close test and measured bounded-ticket recovery
passed; native provider callback cessation is not guaranteed or inferred.

Startup enumeration timeout is 20 s, Stopped and canceled-operation completion
timeouts 10 s. A provider failing to complete cancellation is diagnosed as
backend failure, does not keep the context or worker indefinitely; an installed
late completion delegate attempts to close a late result independently.
If registration itself fails, the worker still polls/cancels the native
operation. An observed timeout, contradictory status, failure to revoke or
indefinite native call requires investigation, not a qualified normal path.
These bounds apply to our waits, not an assertion that the OS synchronously
returns from arbitrary native COM methods within a hard limit.

## Reproducible qualification

On Windows with native-architecture .NET 10 SDK, CMake, and MSVC/Windows SDK:

```powershell
./tests/windows/run.ps1 -Architecture x64
```

For a desktop virtual MIDI test, start loopMIDI with the two intended fixture
ports **absent** (delete any existing `DQD-B2-A` and `DQD-B2-B` first). Close
unrelated applications using virtual MIDI; never substitute a physical port.
The consumer prompts you to create A and B individually, then to
remove/recreate A while B stays alive. On Windows 10 the observed loopMIDI
input names can carry a numeric suffix (e.g. `DQD-B2-A [1]`), and both WinRT
outputs can be named `MIDI`. The harness selects the one new input and one new
output in the isolated topology delta, not by matching directional display
names, parsing opaque ID spelling, or enumeration position. It requires
unique independent WinMM fixture names and corroborates the input label;
exact IDs are then used in every context. It fails closed on an ambiguous
delta or unrelated endpoint change.

On the Windows 10 desktop, both original WinRT connections reached EndpointLost,
stale open/send/read were rejected, and B still received traffic after removal,
but the original WinMM process continued to enumerate the removed fixture
while retained B handles were open. For the removal/recreation phase the harness
now uses fresh WinMM-only child processes for enumeration and replacement
send/receive, while keeping the original B handle and DQD.MIDI connections alive.
Both original exact WinRT IDs must disappear from the authoritative inventory
before recreating A; the new directional presences and original B are checked
again afterward. The tests do not assume that WinMM refreshes its enumeration
in an existing process, nor that removing/recreating a port changes its native ID.

```powershell
./tests/windows/run.ps1 -Architecture x64 -FixtureA DQD-B2-A -FixtureB DQD-B2-B -Interactive
```

Alternatively download the matching `windows-product-x64` CI artifact, extract
it, and with native .NET 10 run in the extraction directory (no native SDK):

```powershell
Get-Content revision.txt
dotnet WindowsConsumer.dll DQD-B2-A DQD-B2-B --interactive
./windows_native_fault_tests.exe DQD-B2-A b2-fixture-a.ids
```

The consumer writes `b2-fixture-a.ids` beside its DLL only on success; the fault executable reads the exact current directional IDs from that file. Do not change the fixture topology between the two commands. Both commands must finish successfully. Save combined output and identify the
loopMIDI/provider version. The native fault executable is a separate test-only
build, exercises actual FromIdAsync/port result guards using injected retirement,
null/mismatch/HRESULT and cancellation barriers, actual unexpected watcher Stop
and explicit reobserver, and an actual paused virtual receive callback, and never replaces the production DLL. The ordinary
consumer exercises real native activation before traffic, validates all seven
message families independently with WinMM, time brackets, explicit route
selection, held topology drain, 100 receive/open/close cycles, and real capture
overflow; no I/O without explicitly named fixtures. CI x64/ARM64 builds and
checks machine/dependencies/export, test-only state and partial-start fault
tests, neutral unpackaged activation with no explicit caller init and STA, and
recreate. A CI smoke success is not a virtual exchange result.

Native build/load, real x64 I/O and topology, controlled fault/lifetime
coverage, common-core and Linux build/load regression have passed as listed
above. The intermittent ARM64 fault-test crash is under investigation.
ARM64 I/O, physical/provider coverage and broader resource measurements remain
deferred; no claim of qualified callback cessation or physical order/latency.
Broader qualification and NuGet packaging are not part of B2.
