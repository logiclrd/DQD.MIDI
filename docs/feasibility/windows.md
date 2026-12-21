# Windows MIDI 1.0 feasibility — P1

**Feasibility investigation complete; conditional viability pending Arc Direction's contract decision.** This note separates documented API capabilities,
probe-enforced policy, and native observations. The initial implementation
was prepared on a Linux executor without a .NET SDK or Windows runtime.
Windows CI smoke and substantial desktop virtual-loopback qualification succeeded; the critical stale-selection race has been reproduced under synthetic delay.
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
  pass both checks. T6c establishes a stale-selection misroute to a replacement; whether a
  previously opened native port retargets is not established. Do not add a timer or another enumeration to pretend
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

## Desktop manual observations (Windows 10 x64)

User's unpackaged desktop: Windows 10 build 19045, SDK 10.0.402,
.NET runtime 10.0.16 x64, Stopwatch frequency 10 MHz, package status 15700,
RoInitialize S_FALSE. Successful Release build and both watcher starts,
enumerations and stops. Initial inventory had zero inputs and one built-in
output; no physical MIDI hardware. The user then installed loopMIDI solely
as an explicit qualification fixture (provider version not yet recorded).
VMPK used as interactive event generator; separate WinMM PowerShell stimulus
supplied exact bytes. None is a proposed library dependency.

- T1 desktop native build/start/stop: pass; desktop projection package version
  and local self-test invocation not supplied (CI qualified both).
- T2 core topology: pass; live Added/Updated/Removed for both directions,
  stable unrelated tokens, two outputs both named MIDI with distinct full
  native IDs. Unicode/explicit rename not exercised.
- T3: pass on loopback. VMPK generated 86 observed channel messages in order.
  Separate WinMM stimulus accepted exactly the nine specified messages and
  20 identical Note Ons; receiver reproduced all 29 in order, consecutive
  connection sequence 119–147. Burst: 8 share one native timestamp, 12 share
  the next; first-to-last managed ingress 923.4 microseconds. No implication
  of wire latency or callback ordering across concurrent native callbacks.
- T4: pass on loopback. Second independent WinRT receiving process observed
  C0 00 and CF 7F on A; C0 01 and CF 7E on B; distinct same-named output IDs
  selected exactly. Four out-of-range commands, unknown connection, closed
  connections and a live input connection all rejected without native calls.
  No unsolicited traffic in the supplied trace. Separate process, not an
  independent receiving API.
- T5: pass for observed removal/reappearance. The originally deleted default
  loopMIDI port's full input and output IDs were reused by a differently named
  incarnation; later repeated deletion/recreation reused the immediately
  preceding IDs. Old tokens rejected even when full IDs present again.
  Open A connections terminal on removal; fresh explicit connections required
  for subsequent delivery, with new receive sequence starting at 1. B's
  unrelated live connection continued receiving. No suppressed callbacks
  observed in the supplied excerpts; old native handles explicitly disposed
  successfully. This does not establish a universal native non-retargeting
  guarantee before loss is observed.
- T6a/b: pass for local guards only. 30-second pre-open delay with removal
  observed -> rejection before any native call. 30-second post-result delay
  on input with removal observed -> candidate not published, terminal and
  native disposal successful. No actual overlap with FromIdAsync established.
- T6c: **strict incarnation guarantee demonstrably violated under synthetic local
  watcher delay.** Two separate desktop processes observed full input/output ID
  reuse from virtual port A to differently named C. Sender held the output
  Removed callback before updating state; receiver processed Removed and Added
  normally and opened C's fresh input token. Sender opened old A output token 4
  after C existed: native FromIdAsync succeeded, returned the identical ID,
  and both local guards permitted publication (connection 1). Explicit PC
  C0 2A was accepted and independently received on C (receiver connection 1,
  sequence 1). Releasing the hold terminalized sender connection 1 and the
  queued Added minted a fresh output token 7. No natural delay frequency or
  actual physical-device race was measured; this is a stale *selection/open*,
  not proof that a previously opened native port retargets. Manual hold/release
  worked and the unrelated input watcher remained active. A previous timed
  trial published a stale open but did not send before removal.
  User agreed the practical risk is acceptable for continued qualification:
  observed presence tokens must invalidate on removal, selections must clear
  rather than transfer to a replacement, and no automatic rebinding is allowed.
  Document the residual race rather than add arbitrary waits/name fallback.
  Arc Direction must ratify the final contract; actual FromIdAsync overlap
  remains unverified.
- T7a: pass on dedicated bare-metal Windows 10 desktop (Ryzen 9 3900X,
  X570, 32 GB DDR4, high-latency remote desktop). Independent WinMM
  timed stimulus accepted 3,808 identical Note Ons in 60.005146 s (~63.46/s).
  Stress completed 100/100 sequential 100 ms open/close cycles in
  10,078.4854 ms; 625 receives inferred from contiguous trace event count,
  six or seven per cycle in the supplied excerpts. No native dispose failures
  or post-terminal receives observed in the supplied trace; not a full
  machine-parsed log.
- T7b: output close, old-output PC rejection and fresh independent output
  acceptance observed; no independent delivery proof for those PCs. Same
  endpoint concurrent connections 104/105 and 104/106 received together;
  closing either the newer or older connection left the other receiving
  during the same stimulus. A rapid close/reopen/join caused apparent
  silence on 104 and again on 107; open 105 revived both 104/105, whose
  native timestamp increments were ~15–16 ms while adjacent managed
  ingress timestamps were separated by microseconds. For 107, close 106
  terminal to fresh publication took 1.342 ms; native open succeeded and
  thread 16 logged both publication and the join result, having previously
  received MIDI for 106. The user then began new stimulus and commanded
  an unrelated input open with 30-second pre-native delay followed by
  join: 107 began receiving immediately, before another native open.
  Strong evidence of command-interpreter starvation, rather than a need to
  reopen the MIDI driver: the original async command loop could resume inline
  on a WinRT completion thread and block it in Console.ReadLine. This is an
  inferred mechanism, not a captured native stack. Corrected diagnostic
  interpreter uses synchronous waits only on the dedicated MTA main thread,
  preserving async probe jobs and callbacks. Added logged thread invariant
  and no-traffic interactive CI regression; focused manual close/reopen
  and output-close receive requalification pending on that version. Not evidence
  of a native port-lifetime bug.
  The user superseded the synchronous main-thread interpreter with a dedicated
  console-input reader, channel-fed async command loop and separate scroll
  region (branch head `0cc2bc8da8fac7899bdc16c7dff26b766edde136`). Rapid
  close/reopen requalification **PASS**: connection 1 terminal at receive 216,
  disposed successfully; connection 2 published 15.706 ms after terminal,
  jobs pending=0, first receive 8.467 ms after publication at sequence 1,
  then consecutive receives with approximately 16 ms intervals. No further
  command required. The original ~63/s stimulus was inadvertently retained because the old
  PowerShell ad hoc compiled type was still loaded; user confirmed this. Follow-up retains the user's UI/reader isolation,
  restores asynchronous buffered trace and serialization ordering, real async
  command waits and redirected/CI-compatible compact JSON. Regression test
  checks commands do not execute on blocking reader, trace order and stop.
  Follow-up Windows CI passed on `85214e0b38698d0361d4ea78a6e61a822688cf2b`
  (run 50854062800). Final desktop T7b **PASS**: separate C input (connection 1)
  and B output (2); close B between C receive sequences 32/33 with normal
  200.217 ms ingress interval. Close C at sequence 52, native dispose succeeds,
  explicit reopen publishes connection 3 after 5.707 ms; first new receive
  sequence 1 arrives 200.446 ms after old last receive, consistent with ~5 Hz
  stimulus and no missing interval. No subsequent command was necessary.
- T7c: shutdown and pending-open checks **PASS**. Active C input connection 3,
  independent B output connection 4; attempt 5 native open succeeded before
  input watcher stop, held in 30 s post-native delay. Input terminal at receive
  278, watcher Stopped acknowledged, connection 3 disposed successfully in
  8.736 ms from command; no further receives in the supplied trace. Candidate 5
  rejected after delay and disposed unpublished, with zero delivered receives.
  Output 4 remained live until context-stop terminal; output watcher stopped,
  native disposal successful, context-stop completed failed=false, jobs pending=0.
  Both old presence tokens and PC on retired connection rejected, quit logged.
  Final directional usability check PASS in T8 below. No actual native-call
  cancellation or callback quiescence established; pending open was artificially
  delayed after native result.
- T8: completed the available failure-path characterization on a fresh
  unpackaged desktop process. Reader started separately from command loop;
  initial counts 2 inputs / 3 outputs. Selected B output token 5, connection 1;
  stopped only input watcher (seq 37–40), then C0 2A native send accepted
  (seq 42–43), completing T7c directional usability. Held B's real output
  Removed notification before applying it to inventory (seq 45–47); no
  replacement or Added was reported during hold. Existing connection 1's
  explicit C0 2B send returned normally with current=true and
  deliveryProven=false (seq 49–50). A fresh open using stale token 5 also
  returned a non-null port with identical ID and published connection 2
  (seq 52–56). Native acceptance is not endpoint liveness or delivery proof;
  no independent delivery measurement and no send on connection 2 in this
  trial. Neither null open nor native exception/RO_E_CLOSED could be induced
  by this fixture. On release, the actual removal retired token 5 and
  terminalized both connections with reason removed (seq 61–64). Brief
  showed only unrelated C output and synth, no live connections; stale send
  and open rejected locally without native invocation (seq 70, 72). Quit
  stopped the remaining watcher, disposed both retained native ports
  successfully, joined all jobs (pending=0), context-stop failed=false
  (seq 75–86). Local state/loss/shutdown guards qualified; native open/send
  error branches remain empirically unexercised, not reported as passing.
  No physical hardware, native failure or watcher abortion induced.

## Qualification ledger

Local executor is Linux and has no dotnet command. No WinRT code executed
or compiled locally. First CI results are recorded above; repeat on a user's
Windows desktop for device and timing behavior. See the README for commands.

| Requirement | Classification | Next evidence |
| --- | --- | --- |
| Unpackaged x64 activation and watcher start/stop | Observed passing on Windows Server CI and Windows 10 desktop | Desktop projection package version/local self-test |
| ID-based directional enumeration/open and watcher lifecycle | Documented API; observed passing stable topology and duplicate-name selection | Unicode/rename not exercised |
| Presence invalidation and byte validation | CI self-test plus observed T3–T5 guards and I/O | T6 stale selection limitation observed |
| ID stability and reuse across removal/device replacement | Actual full-ID reuse observed (same and different names); no persistent-identity claim | T6 replacement delivery observed; physical fixtures untested |
| Atomic observed-presence + native open | Not provided by documented API; strict guarantee violated in T6c under synthetic delay | Natural incidence and actual native interval overlap unverified |
| Output acceptance, error after disconnect | Exact virtual delivery observed in separate receiver; T8 native send/open accepted even after Removed ingress held before state application | Native error/RO_E_CLOSED/null not induced; physical-device behavior unverified |
| Raw bytes, callback timing, identical events/order | Exact independent 29-message stimulus observed in order, identical burst preserved | Concurrent native callback ordering remains unverified |
| Independent loss/close, stale callback behavior and teardown | Local guards implemented; watcher Stopped completion documented; native port quiescence unverified | T7a/b/c passed; T8 half-stopped output PC accepted, removal terminalized both stale connections |
| Empty inventory vs failure vs null/exception | Empty input inventory observed; T8 stale local rejections distinguished from successful native operations | Genuine native open/send error and watcher abortion not induced |
| Neutral-TFM and six-RID deployment | Unverified, not in implementation scope | C1/B2/Q1 (arm64 runtime separate) |

## Provisional recommendation to Arc Direction

WinRT is a viable candidate **with a documented limitation**, subject to
Arc Direction's acceptance of the adjusted contract. All practicable P1
manual experiments are complete; genuine native failures were not induced.
T8 reinforces that neither native send acceptance nor non-null native open
proves endpoint liveness after a removal. Logically retire observed loss and
never infer delivery or suppress/reinterpret native errors as success. T6c demonstrated that delayed local removal processing can allow
an explicit stale selection to open and send to a replacement endpoint using
the same native ID. A presence token identifies an observed incarnation, not
an independently verified native incarnation. Once observation is retired,
reject stale selections and terminalize connections; consumers should clear
selection rather than transfer it to a new presence. No automatic reopening,
name fallback, artificial waits, or extra enumeration to imply atomicity.
The user accepted the practical risk in the Step Implementation conversation;
this is not proof of a natural race's frequency. C1 must treat observed token,
native key, connection generation and native lifetime evidence separately.
No alternative backend or mandatory MIDI Services dependency is recommended
on this evidence alone.
