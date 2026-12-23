# Heresy M2 — DQD.MIDI integration handoff

Consume the verified public **DQD.MIDI 1.0.0** package after Arc Direction
confirms publication and exact public restore. Pending publication, see
[packaging](packaging.md) for local exact-candidate testing only. No change
to Heresy is part of R1.

```xml
<PackageReference Include="DQD.MIDI" Version="[1.0.0]" />
```

The ordinary net10.0 RID publish in Heresy's
[release workflow](https://github.com/logiclrd/Heresy/blob/main/.github/workflows/release.yml)
already targets the six supported RIDs with self-contained apphosts. NuGet
selects the native file; check the deployed DQD.MIDI.dll and matching native
binary against publication evidence in every release RID. Do not separately
copy native binaries, add a resolver or build native code. Framework-dependent
deployments require .NET 10. See [README](../README.md) for system requirements
and limits (in particular Linux GLIBCXX_3.4.30, accessible sequencer,
and macOS main service); no inferred OS minimum, no NativeAOT/trimming/single-file
qualification.

## Host and feature boundary

- Before any dependency uses CoreMIDI, audit actual startup order. On Mac,
  DQD.MIDI must be the first and exclusive CoreMIDI integration in the process
  for its lifetime. Call `MidiContext.TryInitializeProcess(Action<Action>? dispatchToMainThread = null)`
  explicitly with the approved native-main service. On 15+ enqueue exactly once
  on the actual OS main thread and return promptly (never synchronous wait on
  the caller); service the native main event loop, including during waits or
  prompts. An Avalonia UI synchronization context alone is not proof of main
  thread/loop correctness. On Linux/Windows this preparation checks the ABI
  without activating MIDI infrastructure. Mac process anchor remains resident;
  contexts and routes have independent lifetimes.
- `MidiProcessInitialization.IsInitialized` / `Error` and
  `MidiContext.TryCreate()` returning `MidiAvailability.Context` / `Error`
  are feature boundaries. Report granular failure and keep the rest of Heresy
  operational. Do not represent failure as an authoritative empty inventory.
- Own and dispose the context, routes and cancellation source deliberately.
  No MIDI transport operation that may block/allocate belongs on the audio
  callback; consume/control on a non-realtime worker and hand normalized
  note/control events to the existing audio engine through a bounded realtime
  mechanism. Library never calls app callbacks.

## Selection and consumption

Use `GetInventory()` and its `IsAuthoritative` independently of
`Diagnostic` (an authoritative snapshot can carry a warning).
Keep input and output selection independent. Store a current immutable
`MidiEndpoint` descriptor scoped to its context; compare presence using
`SamePresenceAs`, not name/detail/index. Check `AddressableGroups` and
`GetGroupSupport(int)`: Linux/Windows group 0 only, Mac 0–15; choose group 0
explicitly by default. Addressable Unknown may be attempted, Unsupported
or unaddressable must not open. Every successful open has a fresh
`MidiConnection.Generation`; never treat an old generation as a new route.

The following signature-checked illustration uses app-owned selection,
cancellation and cleanup functions (see README for a subscriber loop and
native-main services):

```csharp
var prep = MidiContext.TryInitializeProcess(PostToNativeMain);
if (!prep.IsInitialized) { Report(prep.Error); return; }
var availability = MidiContext.TryCreate();
if (availability.Context is not { } midi) { Report(availability.Error); return; }
using (midi)
{
    var inventory = midi.GetInventory();
    if (!inventory.IsAuthoritative) { ReportInventory(inventory); return; }
    using var input = midi.OpenInput(selectedInput, group: 0, cancellationToken: stop);
    // selectedInput must come from the current authoritative observation.
    try
    {
        while (!stop.IsCancellationRequested)
        {
            ulong version = midi.ActivityVersion;
            while (midi.TryReadChange() is { } change) ApplyTopology(change);
            while (input.TryRead() is { } reception) Consume(reception);
            if (input.Terminal is { } terminal)
            {
                ReportTerminal(terminal);
                break;
            }
            midi.WaitForActivity(version, stop);
        }
    }
    catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
    finally { ReleaseOwnedNotesAndBends(input.Generation); }
}
```

Route open/read/send/refresh can fail with `MidiTransportException`
(Failure, Diagnostic); handle at the feature or route boundary, not
as application fatal error. An explicitly selected independent output uses
`midi.OpenOutput(selectedOutput, group: 0, cancellationToken: stop)` and
`output.Send(new MidiMessage((byte)(0xC0 | channel), program))` with channel
0–15 and byte program 0–127. Acceptance is not delivery; no automatic traffic.

All seven channel-voice families 8x–Ex, exact status/data bytes including
zero-velocity Note On and duplicates, two bytes for C/D. Heresy owns semantics
(note-on-zero as off, pitch-bend 0–16383 from LSB + (MSB << 7), neutral 8192,
bend-range, program delta, channel/track and preview policy). Each
`MidiReception` contains Endpoint, Group, Generation, Sequence, Timestamp,
Message. Timestamp uses Stopwatch.GetTimestamp/Frequency domain at native
ingress, sequence orders one generation including ties. Do not sort or
coalesce raw input, invent cross-device total order, or interpret as TimeSpan
or absolute wall ticks.

## Failure and recovery

Use the terminal reason, not fabricated Note Off traffic: GroupLost,
EndpointLost, HistoryLost, Overload and other terminal causes relinquish
owned notes/bends for that generation, discard stale data, dispose route.
Dispose/cancellation must also release owned state. History invalidation
means no usable routing inventory; `Refresh()` is explicit (on Mac actual
main for fresh advisory manager read), drain ordered changes, obtain a new
authoritative snapshot, explicitly reselect and reopen. Never automatically
open, route, send, retry or pair by display name/index. Output loss must not
mute an unaffected input. The diagnostic's bounded initial HistoryLost
fresh-context policy is an example consumer policy, not automatic library
recovery.

Mac: 15 directional metadata can remain Unknown; 26 supplies positive
support where the provider publishes it. Unobservable dynamic changes and
static disable remain accepted limits; current state reflects last
provider-visible observation, and observed changes fence exact stale group
selections. Unreadable individual metadata can warn without destroying
authority. Only initial native client creation -304/zero out-ref has a bounded
retry; efficacy not established by real reproduction. No post-activation
automatic restart. See [transport contract](transport.md),
[macOS backend](backends/macos.md), [Windows backend](backends/windows.md) and
[Linux backend](backends/linux.md) for scoped failure, teardown and accepted
identity/provider limits. See README diagnostic commands to independently verify
actual host behavior; never open arbitrary ports during tests.
