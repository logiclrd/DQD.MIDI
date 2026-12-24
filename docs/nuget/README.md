# DQD.MIDI

A neutral, headless .NET 10 library for explicit MIDI 1.0 device input and
output. MIT licensed. DQD.MIDI preserves exact two- and three-byte channel
voice messages, native ingress timestamps in the application's Stopwatch
clock domain, observed endpoint presence and independent connection generations.
It is a transport, not a synthesizer, sequencer editor, scheduler or audio API.

## Installation

Install from NuGet into your .NET 10 application:

```sh
dotnet add package DQD.MIDI
```

To pin an exact version, use a bracketed PackageReference, for example:

```xml
<PackageReference Include="DQD.MIDI" Version="[1.0.0]" />
```

Choose the desired package version. DQD.MIDI targets `net10.0` and ships
with native libraries for the supported runtime identifiers (RIDs).
NuGet and .NET select the appropriate native asset automatically. Use the
managed and native assets from the same package; do not substitute native
libraries, install a custom interop resolver, or mix independent copies
of DQD.MIDI in one process.

## Application startup

Use the same process initialization on every supported platform. Follow
these requirements to keep application code portable:

1. Make DQD.MIDI the first and exclusive integration with native MIDI
   services in your process, including application dependencies. Other
   processes are unaffected.
2. At startup, on the actual OS main thread, call
   `MidiContext.TryInitializeProcess` with a main-thread dispatch service
   (`Action<Action>`).
3. The dispatch service must enqueue each supplied action exactly once for
   execution on the actual OS main thread, then return promptly without
   blocking for completion. Do not use an arbitrary synchronization context
   or a worker thread as a substitute.
4. Keep the native main event loop serviced for the lifetime of the
   application. Run blocking reception and other long-running work on a
   separate application-owned worker, never on the main event loop or a
   real-time audio thread.

```csharp
using DQD.MIDI;

// On the actual OS main thread, as early as startup allows.
// PostToHostMain(Action) is supplied by your application or host framework.
var prep = MidiContext.TryInitializeProcess(PostToHostMain);
if (!prep.IsInitialized) {
    Console.WriteLine(prep.Error?.Diagnostic);
    return; // Disable MIDI only.
}

// Start the MIDI consumer on a worker; keep the native main loop running.
```

Preparation is explicit and idempotent. It checks native compatibility
and activates process infrastructure where required. The library uses the
dispatcher only if needed; it may perform preparation inline when already
on the main thread. The dispatcher is not retained. No runtime-specific
conditional is necessary.

Successful preparation does not guarantee provider availability or verify
ongoing event-loop service. There is no process preparation object to
dispose; dispose each context and route separately.

### GUI and headless hosts

In a GUI application, use the host framework's asynchronous posting service
to its actual OS main thread. For example, in Avalonia,
`action => Dispatcher.UIThread.Post(action)` is suitable when the UI thread
is the native main thread and the native platform event loop remains serviced.
Perform initialization before any dependency opens native MIDI services.

In a headless application, start from a synchronous entry point on the actual
native main thread. If the host does not provide a posting service, provide
a thread-safe queue of actions and service it on that thread in conjunction
with the host OS's native main run loop. Merely draining a managed queue or
using an async Main or Task.Run does not service the native event loop.
Keep the loop running during input prompts, waits and other application work,
using workers for blocking operations. DQD.MIDI does not supply an event
loop or initialize a UI framework.

## Create a context and use MIDI

After successful process preparation, establish a context with `TryCreate()`.
The following receive example is run on an application-owned worker. If a
selection requires UI interaction, marshal that interaction through your
application's dispatcher.

```csharp
using DQD.MIDI;

var result = MidiContext.TryCreate();
if (result.Context is not { } midi) {
    Console.WriteLine(result.Error?.Diagnostic);
    return;
}
using (midi) {
    var snapshot = midi.GetInventory();
    Console.WriteLine(snapshot.Diagnostic); // May warn even when authoritative.
    if (!snapshot.IsAuthoritative) return;
    // User chooses an actual immutable descriptor from this very snapshot.
    MidiEndpoint? inputEndpoint = SelectInput(snapshot.Endpoints);
    if (inputEndpoint is null) return;
    // The selected group must be addressable and not known unsupported.
    int? selectedGroup = SelectGroup(inputEndpoint);
    if (selectedGroup is not int group) return;
    using var input = midi.OpenInput(inputEndpoint, group, cancellationToken: stop);
    try {
        while (!stop.IsCancellationRequested) {
            ulong observed = midi.ActivityVersion;
            while (midi.TryReadChange() is { } change) ApplyTopology(change);
            while (input.TryRead() is { } received) Consume(received);
            if (input.Terminal is { } terminal) {
                ReleaseOwnedNotes(input.Generation, terminal);
                break;
            }
            midi.WaitForActivity(observed, stop);
        }
    } catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
}
```

The selection/UI, note ownership, handling and cancellation functions in this
illustration belong to the consumer. For an explicitly selected output
descriptor, use:

```csharp
using var output = midi.OpenOutput(selectedOutput, group: selectedGroup);
output.Send(new MidiMessage(0xc0, 42)); // C0 2A, Program Change on channel 0
```

Native acceptance is not delivery. No opening, pairing, sending, echoing,
or reconnection happens implicitly; there is no automatic fallback to a
different endpoint or group. A `MidiTransportException` carries a failure
classification and operation/domain/native code/message; inspect a route's
stable `Terminal` for the first cause of retirement.

- Inputs and outputs are **separate** observations. Names/details are for
  display/disambiguation, never identities. Keep the selected descriptor.
  `SamePresenceAs` compares presence within its original context; group epochs
  and connection generations further constrain selection. Lost observation
  requires explicit new selection and open, never reconnect by name or index.
- Discover group availability from the selected endpoint, independently of
  the platform. Each bit in `AddressableGroups` represents a group from 0 to
  15 that can be addressed. `GetGroupSupport(group)` reports Supported,
  Unsupported, or Unknown for that direction. Offer only addressable groups
  that are not known Unsupported; an addressable Unknown group can be attempted.
  Do not assume that additional groups exist, or that a group is supported
  simply because it is addressable. No group fallback.
- All seven families (80–EF), channels 0–15, exact original data bytes,
  duplicates, Note On with zero velocity, and 14-bit bend bytes preserved.
  C/D families have two bytes. No SysEx, SMF, MIDI 2.0 channel voice or
  implicit timing/semantic transformation. `Timestamp` is a raw
  Stopwatch tick captured at native ingress, not wall clock; divide
  tick differences by `Stopwatch.Frequency`. Sequence is per generation;
  read order is not sorted/deduplicated or synchronized across devices.
- Do not call blocking/allocating transport operations on a real-time audio
  thread. Use an app-owned consumer thread and hand off to your audio engine
  through its own appropriate bounded real-time structure. MIDI events are
  pulled, not delivered through application callbacks. Native queues are
  bounded (64 endpoints, 64
  connections, 64 waits per context; 1,024 input records per route and 256
  topology records). Capacity, overflow and invalid history surface
  explicitly; read the first terminal, release application state and dispose.
- Refresh is explicit; it does not drain topology history. Call
  `midi.Refresh()` on the actual native main thread for the freshest available
  provider metadata. Keep the main loop serviced, and retry explicitly if
  `HistoryLost` indicates reconciliation is pending. Non-authoritative
  inventory is unusable for routing. Neither refresh nor context recreation
  can force the provider to publish unavailable metadata.
- Provider ID/ref reuse before native loss ingress is an accepted identity
  safety limit, not an absolute physical-device identifier. Known loss is
  fenced at ingress; no stale route retargeting or retry of sends. The
  [transport contract](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/transport.md)
  explains ordering, authority, teardown and recovery precisely.

### Provider and lifecycle caveats

Group support can remain Unknown. Providers may not publish every dynamic
metadata update or endpoint disable as a removal. Observed metadata updates
still invalidate affected groups. Individual unreadable observations may be
omitted with an authoritative warning; ambiguous global history invalidates
the inventory.

Native process infrastructure and library images may remain resident until
process exit, independently of context disposal. Failed preparation after
native activation may require restarting the process; context recreation
does not reset process infrastructure. Cancel outstanding work and dispose
routes and contexts when no longer needed. Do not assume that canceling a
native provider operation guarantees its immediate termination.

See [the transport contract](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/transport.md)
for details of the public API's behavior, lifecycle and failure cases.

## Deployment and runtime requirements

For ordinary framework-dependent application deployment, install the
appropriate .NET 10 runtime on the target machine. The package already
contains the required native MIDI libraries; no native development tools
or manual copying of libraries are needed.

### Self-contained deployment (optional)

If you want to distribute an application without requiring an installed
.NET runtime, publish that application as self-contained for a target RID:

```sh
dotnet publish -c Release -r RID --self-contained true
```

Replace `RID` with the desired supported runtime identifier from the table below. This is an
application publishing option, not a requirement for using DQD.MIDI.
Trimming, native AOT, single-file deployment, musl and other RIDs/TFMs
are outside the supported deployment configurations.

### Supported runtime identifiers and system dependencies

| RID | System requirements |
| --- | --- |
| win-x64, win-arm64 | Unpackaged desktop with classic WinRT MIDI and system WinRT/COM infrastructure. No Windows MIDI Services, SDK, WinMM fallback or separate VC runtime required by design. |
| linux-x64, linux-arm64 | Compatible glibc, libstdc++ (direct symbols through GLIBCXX_3.4.30), libasound.so.2, accessible ALSA sequencer (usually /dev/snd/seq); no ALSA development headers, JACK, PipeWire, audio device or display needed. |
| osx-x64, osx-arm64 | CoreMIDI, CoreFoundation and Foundation/system libraries. |

The Linux native libraries directly require symbols through GLIBC_2.17,
GLIBCXX_3.4.30, CXXABI_1.3.9 and ALSA_0.9. These are direct library
requirements, not a minimum supported distribution; .NET and other system
dependencies may impose further requirements. Use an OS supported by .NET 10
and the applicable MIDI provider. An available native library does not imply
an available or accessible MIDI provider. Applications can continue to
operate with MIDI unavailable.

These platform-specific dependencies and provider details do not change the
application initialization and usage pattern described above. See the notes for
[Linux](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/linux.md),
[Windows](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/windows.md)
and [macOS](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/macos.md).

## License and source

DQD.MIDI is MIT licensed. The [source repository](https://github.com/logiclrd/DQD.MIDI)
contains the full API documentation.
