# Windows MIDI 1.0 feasibility — P1

**Gate unresolved.** This note separates documented API capabilities,
probe-enforced policy, and native observations. The initial implementation
was prepared on a Linux executor without a .NET SDK or Windows runtime.
The first Windows CI smoke succeeded; hardware/race observations need manual qualification.
Neither a successful native smoke nor a successful state self-test qualifies
the complete backend.

## Source and environment

- Arc: Cross-platform MIDI 1.0 device transport; Step 1 (P1).
- Observed start: `arc/midi-1-device-transport` at
  `f76197abf7e74d360668acac911ff5458ddb244d`, PR #2 draft;
  main/PR base `18a2cad1a271b060cb7faf722639d37ff441944d`.
- Probe: [source and commands](../../probes/windows/README.md).
  Managed console, experimental `net10.0-windows10.0.19041.0` target,
  SDK-selected Windows projection. CI uses Windows Server runner
  `windows-2025`, x64 .NET 10 SDK via setup-dotnet, framework-dependent
  `win-x64`. A probe-local global.json restricts SDK selection to stable .NET 10
  feature bands; run from the probe directory. See actual CI results below.
- No package manifest, WinUI, UI dispatcher, third-party provider dependency
  or production interop boundary. Confirm unpackaged with
  GetCurrentPackageFullName (15700); explicit main-thread MTA RoInitialize
  with balanced uninitialization. Managed async continuations/thread-pool
  callbacks, no dispatcher. Record activation/initialization outcomes.
- The OS-specific TFM supplies the projection reference at build time;
  a platform-neutral `net10.0` consumer cannot be assumed to reference
  this directly. The neutral-TFM packaging/interop decision is pending C1.
  A thin native shim remains an option, but cannot solve a missing underlying
  identity guarantee merely by changing languages. Native arm64 run and
  consumer restore/publish tests are outstanding. The TFM is not a selected
  minimum OS version.

## What the documentation establishes

Primary references (consulted during P1):

- [Classic MIDI API](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi),
  [MidiInPort](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi.midiinport)
  and [FromIdAsync](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi.midiinport.fromidasync):
  direction-specific selectors, asynchronous ID-based construction;
  MidiInPort exposes DeviceId and MessageReceived, is agile and supports
  both threading models. Microsoft recommends replacing a disconnected
  input port rather than using it indefinitely. Probe never replaces automatically.
- [MidiOutPort](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi.midioutport),
  [output FromIdAsync](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi.midioutport.fromidasync),
  [IMidiOutPort](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi.imidioutport):
  output ID-based construction independently of input; returned interface
  is disposable and has DeviceId and SendBuffer. [SendBuffer](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi.midioutport.sendbuffer)
  documents RO_E_CLOSED as indicating disconnection. This is not a
  promise of immediate disconnection detection or hardware delivery on success.
- [DeviceWatcher](https://learn.microsoft.com/en-us/uwp/api/windows.devices.enumeration.devicewatcher)
  and [Stop](https://learn.microsoft.com/en-us/uwp/api/windows.devices.enumeration.devicewatcher.stop):
  initial Added notifications then EnumerationCompleted; subsequent
  topology notifications; Stop returns during stopping and Stopped indicates
  in-process watcher event delivery has completed. Wait for Stopped before
  restarting (probe never restarts a watcher).
- [IMidiMessage](https://learn.microsoft.com/en-us/uwp/api/windows.devices.midi.imidimessage):
  RawData includes status byte; Timestamp is relative to port creation.
  The latter is not the required Stopwatch domain; probe stamps C# handler
  entry and preserves native relative time separately.
- [Desktop WinRT APIs](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/desktop-to-uwp-enhance)
  and [desktop restrictions](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/desktop-to-uwp-supported-api):
  SDK-managed WinRT projection using a Windows TFM under modern .NET;
  some APIs require identity or desktop-specific alternatives. Availability
  of reference symbols is not proof of successful unpackaged execution.
- [RoInitialize](https://learn.microsoft.com/en-us/windows/win32/api/roapi/nf-roapi-roinitialize)
  and [GetCurrentPackageFullName](https://learn.microsoft.com/en-us/windows/win32/api/appmodel/nf-appmodel-getcurrentpackagefullname):
  thread/apartment initialization and reliable package identity query.

No cited API exposes an endpoint incarnation argument in FromIdAsync or a
transaction shared with watcher notification delivery. DeviceId on the
returned port is the initialization identifier, not an independently verified
physical device or incarnation cookie. The documented disconnection behavior
is useful but not a guarantee about a pre-open remove/re-add with delayed
watcher delivery. Do not confuse the absence of a documented guarantee with
observing an actual misroute.

## Probe policy and limitations

- Exact ordinal string comparison of native IDs, with direction included.
  A presence token is minted for each enabled Add, or enable transition from
  unavailable, retired on observed removal, disable, watcher failure/stop
  or ambiguous duplicate Add. A direction's cached DeviceInformation is
  used to report updates, including interface state/properties returned by
  WinRT; no name, ordinal, or physical-device pairing is used.
- Explicit token selection captures immutable ID/direction/token, checked
  immediately before native call and after native result before publication.
  A returned ID mismatch, null port, failure, or observed stale selection
  never publishes. There is a real gap between precheck and native invocation,
  between OS topology changes and watcher ingress, and between native result
  and managed continuation. Artificial delays are marked and only test
  specific local windows. In particular, delayed Removed application can
  leave stale observation temporarily current; a same-ID returned port could
  pass both checks. Whether OS/native port semantics prevent retargeting is
  not established. Do not add a timer or another enumeration to pretend
  this gap is closed.
- Each published port owns a new connection ID. Loss immediately marks a
  terminal under the state lock (the lost native object is retained only
  until explicit close/stop to observe suppressed callbacks); all future
  sends/received deliveries gate on current token and live connection.
  Explicit close serializes against native send; watcher loss can occur
  during a send, which is separately reported. No native send while the
  state lock is held; no retry or redirect. The native call can accept before
  local removal is visible and does not prove hardware delivery.
- Earliest feasible managed callback entry uses Stopwatch.GetTimestamp;
  copy validated 2-/3-byte messages to immutable hex before returning.
  Log connection-local increasing sequence, including identical messages.
  Trace order is processing/serialization order, not a claim of native
  callback ordering. The projection or OS may internally queue, and two
  overlapping callbacks could acquire the state lock in ingress-tick order
  or not. Probe preserves both timestamps rather than inventing timing.
- Terminal transition and delivery guard share state lock; native unsubscribe,
  disposal, and watcher Stop do not run inside it. Managed late callbacks
  retain safe managed objects and are rejected, including before publication.
  No arbitrary application callbacks, synchronous console I/O, or native
  sends from OS callbacks. The intentionally unbounded asynchronous trace
  is a diagnostic, not a production event queue. No borrowed native buffer
  leaves receive handler. A genuine native hang, late callback or exception
  is a qualification finding, not something to conceal. Watcher stop waits
  up to 20 seconds for completion; context joins all submitted opens without
  dropping late native results. Lost native objects can emit suppressed
  callbacks until close. Native unsubscribe/close quiescence remains
  unverified; managed state guard does not prove native callback cessation.

## Actual CI observations

[Run #1](https://github.com/logiclrd/DQD.MIDI/actions/runs/50740465725),
commit `ab9419cfd187ca7248ef7da3f3a33f8dbab6e515`, job
`156574213781`: build, local policy self-test, and native smoke all passed.
Windows Server 2025 Datacenter x64 build 26100; runtime .NET 10.0.16;
Stopwatch.Frequency 10,000,000; package identity query returned 15700
(no package identity); RoInitialize(MTA) returned S_FALSE (0x00000001,
already initialized, success). The first workflow selected the runner's
11.0.101 SDK despite installing .NET 10; it compiled a .NET 10 target
and the actual process was running .NET 10.0.16. A follow-up workflow
uses the probe-local SDK policy and records the targeting package.

Native selectors returned distinct interface classes and included the
InterfaceEnabled=True filter. Both Start calls returned Started.
Input EnumerationCompleted had 0 endpoints; output completed with 1
enabled endpoint (Microsoft GS Wavetable Synth); no assumption of a
physical output device. The callbacks ran on managed threads other than
the main thread. Both Stopped events reported Stopped on context stop,
both stop results true, context-stop-completed failed=false.
No ports were opened, no messages sent, no MIDI hardware or virtual
loopback traffic was exercised. This is real native headless unpackaged
activation/enumeration/stop on the runner, not desktop physical I/O proof.

[Run #2](https://github.com/logiclrd/DQD.MIDI/actions/runs/50740720380),
commit `074853c38a45fc7eaeac45940b6ee170e3181e7f`, job
`156575035832`: PASS on all steps, now the requested .NET 10 SDK
10.0.405, Windows SDK projection `Microsoft.Windows.SDK.NET.Ref`
10.0.19041.57. Same Windows Server 2025 build 26100 and .NET runtime
10.0.16 x64, unpackaged status 15700, MTA init S_FALSE, Stopwatch
frequency 10 MHz. Again zero inputs and one output, both initial
enumerations and both Stopped notifications complete, context stop
failed=false. This confirms the .NET 10 build and native smoke route;
there is no test of open, I/O, removal/re-add, or callback/port teardown
under active traffic. Subsequent evidence-only changes do not alter
the tested build/code or require a new P1 workflow run.

## Qualification ledger

Local executor is Linux and has no dotnet command. No WinRT code executed
or compiled locally. First CI results are recorded above; repeat on a user's
Windows desktop for device and timing behavior. See the README for commands.

| Requirement | Classification | Next evidence |
| --- | --- | --- |
| Unpackaged x64 activation and watcher start/stop | Observed passing on Windows Server CI; actual desktop pending | T1 desktop |
| ID-based directional enumeration/open and watcher lifecycle | Documented API | T2 actual topology/duplicate names, T5 |
| Presence invalidation and byte validation | Implemented local guards, CI self-test passed (not native qualification) | T3–T5 |
| ID stability and reuse across removal/device replacement | Unverified, no persistent-identity claim | T2, T5, T6 physical or controlled virtual fixtures |
| Atomic observed-presence + native open | Not provided by documented API; strict guarantee unestablished | T6 actual overlap; independent observation; distinguish synthetic delay |
| Output acceptance, error after disconnect | Documented SendBuffer/RO_E_CLOSED; exact physical delivery and races unverified | T4/T5/T6/T8 independent receiver |
| Raw bytes, callback timing, identical events/order | Documented RawData, probe records copy and local order; OS behavior unverified | T3 exact external source + burst |
| Independent loss/close, stale callback behavior and teardown | Local guards implemented; watcher Stopped completion documented; native port quiescence unverified | T5/T7 stress, stop during receive/open |
| Empty inventory vs failure vs null/exception | Empty input inventory observed; native failure paths unverified | T8 |
| Neutral-TFM and six-RID deployment | Unverified, not in implementation scope | C1/B2/Q1 (arm64 runtime separate) |

## Provisional recommendation to Arc Direction

WinRT is a promising candidate for directional ID-based access and hotplug
observations. **Do not accept it as a strictly incarnation-safe backend yet.**
The exposed API has a string-key asynchronous open, separate topology
notifications and no documented atomic incarnation check. Even successful
manual runs cannot establish impossibility of an unobserved same-ID race.
If actual experiments show a stale port silently retargets, or the specified
strict guarantee cannot be attained without an additional endpoint-instance
primitive, return to Arc Direction to weigh a different host API or an
explicit, documented contract limitation. No such relaxation or dependency
substitution is made by P1. No recommendation to require Windows MIDI
Services or use WinMM name fallback. C1 must treat observed token, native
key, connection generation and native lifetime evidence separately.
