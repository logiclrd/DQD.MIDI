# DQD.MIDI

A neutral, headless .NET 10 library for explicit MIDI 1.0 device input and
output. MIT licensed. DQD.MIDI preserves exact two- and three-byte channel
voice messages, native ingress timestamps in the application's Stopwatch
clock domain, observed endpoint presence and independent connection generations.
It is a transport, not a synthesizer, sequencer editor, scheduler or audio API.

## Installation and deployment

Install from NuGet into your .NET 10 application:

```sh
dotnet add package DQD.MIDI
```

To pin an exact version, use a bracketed PackageReference, for example:

```xml
<PackageReference Include="DQD.MIDI" Version="[1.0.0]" />
```

Choose the desired package version. DQD.MIDI targets `net10.0` and ships
with native libraries for the six runtime identifiers (RIDs) below.
NuGet and .NET select the appropriate native asset automatically. Use the
managed and native assets from the same package; do not substitute native
libraries, install a custom interop resolver, or mix independent copies
of DQD.MIDI in one process.

A framework-dependent application requires .NET 10 on the target machine.
For self-contained application deployment, for example on Linux x64:

```sh
dotnet publish -c Release -r linux-x64 --self-contained true
```

Substitute your target RID. Your application's self-contained deployment
does not require an installed .NET SDK/runtime or native development tools.
Trimming, native AOT, single-file deployment, musl and other RIDs/TFMs
are outside the supported deployment configurations.

| RID | System requirements |
| --- | --- |
| win-x64, win-arm64 | Unpackaged desktop with classic WinRT MIDI and system WinRT/COM infrastructure. No Windows MIDI Services, SDK, WinMM fallback or separate VC runtime required by design. |
| linux-x64, linux-arm64 | Compatible glibc, libstdc++ (direct symbols through GLIBCXX_3.4.30), libasound.so.2, accessible ALSA sequencer (usually /dev/snd/seq); no ALSA development headers, JACK, PipeWire, audio device or display needed. |
| osx-x64, osx-arm64 | CoreMIDI, CoreFoundation and Foundation/system libraries; explicit first/exclusive process preparation and actual main-loop service on macOS 15+. |

The Linux native libraries directly require symbols through GLIBC_2.17,
GLIBCXX_3.4.30, CXXABI_1.3.9 and ALSA_0.9. These are direct library
requirements, not a minimum supported distribution; .NET and other system
dependencies may impose further requirements. Use an OS supported by .NET 10
and the applicable MIDI provider. An available native library does not imply
an available or accessible MIDI provider. Applications can continue to
operate with MIDI unavailable.

## Initialize, select, receive and send

On Windows/Linux you can call `TryCreate()` directly; preparation below
checks native library compatibility without activating MIDI infrastructure
on those platforms.
On macOS prepare explicitly before any other same-process CoreMIDI user
(including all application dependencies). The library must be the first and
exclusive integration in that process, for its lifetime; other processes are
unaffected. Supply the actual OS-main posting service on macOS 15 or later,
and keep the actual native main event loop serviced. The service must enqueue
the supplied action exactly once, promptly return, and not block waiting for
the caller. The library does not retain it; a library success alone cannot
prove that future native main-loop service or exclusive ownership is correct.

Run blocking reception on an application-owned worker thread, not on the
native main thread or a real-time audio thread. The following example uses
application-provided selection, handling, cancellation and main-thread posting.

```csharp
using DQD.MIDI;

// PostToHostMain is the app's real main-thread dispatch service, not
// a generic synchronization context. See host integration below.
var prep = MidiContext.TryInitializeProcess(PostToHostMain);
if (prep.Error is { } preparationError) {
    Console.WriteLine(preparationError.Diagnostic);
    return; // Disable MIDI only.
}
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
    using var input = midi.OpenInput(inputEndpoint, group: 0, cancellationToken: stop);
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
using var output = midi.OpenOutput(selectedOutput, group: 0);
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
- Group addressability and directional knowledge differ. Windows/Linux
  address only group zero without a UMP group header; macOS addresses 0–15
  via MIDI 1.0 protocol UMP. Addressable Unknown can be attempted; known
  Unsupported or unaddressable must not be opened. No group fallback.
- All seven families (80–EF), channels 0–15, exact original data bytes,
  duplicates, Note On with zero velocity, and 14-bit bend bytes preserved.
  C/D families have two bytes. No SysEx, SMF, MIDI 2.0 channel voice or
  implicit timing/semantic transformation. `Timestamp` is a raw
  Stopwatch tick captured at native ingress, not wall clock; divide
  tick differences by `Stopwatch.Frequency`. Sequence is per generation;
  read order is not sorted/deduplicated or synchronized across devices.
- Do not call blocking/allocating transport operations on a real-time audio
  thread. Use an app-owned consumer thread and hand off to your audio engine
  through its own appropriate bounded real-time structure. No app callback
  comes from the library. Native queues are bounded (64 endpoints, 64
  connections, 64 waits per context; 1,024 input records per route and 256
  topology records). Capacity, overflow and invalid history surface
  explicitly; read the first terminal, release application state and dispose.
- Refresh is explicit; it does not drain topology history. Non-authoritative
  inventory is unusable for routing. On macOS use actual main for a fresh
  advisory manager read; off-main invalid mirror may return HistoryLost until
  the main loop services recovery and the caller explicitly retries. Neither
  Refresh nor context recreation can force unavailable provider publication.
- Provider ID/ref reuse before native loss ingress is an accepted identity
  safety limit, not an absolute physical-device identifier. Known loss is
  fenced at ingress; no stale route retargeting or retry of sends. The
  [transport contract](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/transport.md)
  explains ordering, authority, teardown and recovery precisely.

### Host integration on macOS

In a GUI, initialize as early as startup allows, before opening any MIDI
dependency. Audit every component's initialization order. Use the GUI's
actual native-main dispatcher (post, not synchronous invoke), with a running
native event loop; if already on that thread preparation can run inline.
For example, pass an Avalonia application's `action => Dispatcher.UIThread.Post(action)`
*only if* the application establishes that its UI thread is the OS main
thread and its native platform event loop remains serviced. The library
does not initialize a UI framework or verify that assertion.

In a headless console, use a synchronous entry point on the actual OS main
thread and verify it with `pthread_main_np()`; service a host-owned queue and
CoreFoundation's native main run loop (`CFRunLoopRunInMode` in default mode)
there, while consuming on a separate worker. The application is responsible
for keeping that loop running even during an input prompt or wait.
An ordinary async Main or Task.Run alone is not a main-loop service.
Windows/Linux do not use or retain the dispatcher. macOS preparation failure after anchor activation
is fail-closed; restart the application if needed. The native anchor/image
remain resident for process lifetime; contexts and routes dispose separately.

### Provider-specific behavior

macOS may report Unknown directional group support. Some providers do not
publish dynamic function-block changes or represent a static disable as endpoint
removal. Observed metadata updates still invalidate affected groups.
Individual unreadable observations may be omitted with an authoritative warning;
ambiguous global history invalidates the inventory. Initial CoreMIDI client
creation has a bounded retry for a specific transient startup error; there is
no automatic server restart or retry after activation. On Windows, if a canceled
WinRT operation never terminates, its independent COM reference may be retained
for the remainder of the process. The native library stays loaded.

See [the transport contract](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/transport.md)
for the complete API behavior, and the platform-specific notes for
[Linux](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/linux.md),
[Windows](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/windows.md)
and [macOS](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/macos.md).

## License and source

DQD.MIDI is MIT licensed. The [source repository](https://github.com/logiclrd/DQD.MIDI)
contains the full API documentation.
