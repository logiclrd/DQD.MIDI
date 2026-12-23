# DQD.MIDI

A neutral, headless .NET 10 library for explicit MIDI 1.0 device input and
output. MIT licensed. DQD.MIDI preserves exact two- and three-byte channel
voice messages, native ingress timestamps in the application's Stopwatch
clock domain, observed endpoint presence and independent connection generations.
It is a transport, not a synthesizer, sequencer editor, scheduler or audio API.

## Install and deploy

The first stable release is **DQD.MIDI 1.0.0**. Publication is pending at the
time this release-candidate source is prepared. Once the maintainer verifies the
[public package listing](https://www.nuget.org/packages/DQD.MIDI/1.0.0), install
with a normal reference:

```xml
<PackageReference Include="DQD.MIDI" Version="[1.0.0]" />
```

```sh
dotnet add package DQD.MIDI --version 1.0.0
dotnet publish -c Release -r linux-x64 --self-contained true
```

Before publication, test the exact qualified candidate from an extracted
local feed using the isolated configuration in the
[packaging guide](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/packaging.md).
The bracketed PackageReference pins exactly 1.0.0. Replace the example RID with
your target. The package is neutral `net10.0`; the native asset is selected by NuGet
and .NET. Use matching managed/native assets from the same package. Don't copy
DLLs from another build into the application, install an interop resolver or
mix independent library images in one process. A normal framework-dependent
application needs .NET 10; a normal self-contained publish needs no installed
.NET SDK/runtime or C/C++ developer tools. Trimming, native AOT, single-file,
musl and other RIDs/TFMs have not been qualified.

| RID | System requirements |
| --- | --- |
| win-x64, win-arm64 | Unpackaged desktop with classic WinRT MIDI and system WinRT/COM infrastructure. No Windows MIDI Services, SDK, WinMM fallback or separate VC runtime required by design. |
| linux-x64, linux-arm64 | Compatible glibc, libstdc++ (Q1 direct symbols through GLIBCXX_3.4.30), libasound.so.2, accessible ALSA sequencer (usually /dev/snd/seq); no ALSA development headers, JACK, PipeWire, audio device or display needed. |
| osx-x64, osx-arm64 | CoreMIDI, CoreFoundation and Foundation/system libraries; explicit first/exclusive process preparation and actual main-loop service on macOS 15+. |

The exact Q1 prerelease package was qualified on six RIDs: Linux Ubuntu 24.04
hosted loader and structured unavailable ALSA; Windows 2025 x64/Windows 11 ARM64
hosted real inventory; macOS 15 and 26 real virtual exchange on both
architectures. Q1 x64 desktop tests additionally exercised real virtual I/O
on Ubuntu 26.04 (.NET 10.0.15, ALSA 1.2.15.3) and Windows 10 build 19045
(.NET 10.0.16 with loopMIDI). No Linux/Windows ARM64 peer exchange or physical
hardware qualification is claimed. FDD/SCD consumer tests used .NET 10.
The stable 1.0.0 candidate must pass independent qualification with fresh assets;
see the [qualification ledger](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/packaging.md).
The Q1 symbol requirements (GLIBC_2.17, GLIBCXX_3.4.30, CXXABI_1.3.9, ALSA_0.9)
are necessary direct binary requirements, not tested minimum OS versions.
The macOS 11.0 deployment target is not a guarantee of older OS or .NET support.
An available native image is not proof of an available or accessible MIDI
provider. An app can operate with MIDI unavailable.

## Initialize, select, receive and send

On Windows/Linux you can call `TryCreate()` directly; preparation below
checks the native ABI without activating infrastructure on those platforms.
On macOS prepare explicitly before any other same-process CoreMIDI user
(including all application dependencies). The library must be the first and
exclusive integration in that process, for its lifetime; other processes are
unaffected. Supply the actual OS-main posting service on macOS 15 or later,
and keep the actual native main event loop serviced. The service must enqueue
the supplied action exactly once, promptly return, and not block waiting for
the caller. The library does not retain it; a library success alone cannot
prove that future native main-loop service or exclusive ownership is correct.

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
See [MainHost.cs](https://github.com/logiclrd/DQD.MIDI/blob/main/tools/DQD.MIDI.Diagnostic/MainHost.cs)
for the diagnostic's concrete implementation. An ordinary async Main or
Task.Run alone is not a main-loop service. Windows/Linux do not use or
retain the dispatcher. macOS preparation failure after anchor activation
is fail-closed; restart the application if needed. The native anchor/image
remain resident for process lifetime; contexts and routes dispose separately.

Known provider caveats: macOS 15 may give Unknown directional support;
tested providers did not publish some dynamic function-block changes or
represent static disable as removal. Observed metadata updates still fence
affected groups. Individual unreadable observations may be omitted with an
authoritative warning; ambiguous global history invalidates. Only initial
CoreMIDI client creation with OSStatus -304 and zero out-ref has the approved
bounded retry; its actual efficacy has not been established. There is no
unattended server restart or post-activation retry. Windows can retain an
independent async COM reference indefinitely if the canceled operation
never terminates; its native image stays pinned. See
[Linux](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/linux.md),
[Windows](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/windows.md), and
[macOS](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/backends/macos.md)
for exact backend-specific limits and historical evidence.

## Console diagnostic

The independent package job produces a standalone self-contained executable
in the diagnostic directory of each RID's consumer artifact. Extract it
with all companions (on Unix restore executable permission with
`chmod +x DQD.MIDI.Diagnostic` if necessary). From that directory, run
`./DQD.MIDI.Diagnostic` (Linux/macOS) or
`.\DQD.MIDI.Diagnostic.exe` (Windows PowerShell).

Examples shown with the Unix executable; use the Windows name on Windows:

```sh
./DQD.MIDI.Diagnostic list
./DQD.MIDI.Diagnostic watch 30
./DQD.MIDI.Diagnostic listen 0 30
./DQD.MIDI.Diagnostic send 0 42 0
```

No argument means list. Output contains runtime/architecture, inventory
revision/authority and any diagnostic, exact directed display observations,
and masks plus per-group tri-state knowledge. After successful process preparation,
a startup HistoryLost error retries fresh context creation/initial inventory for
up to a 5-second retry budget, with cancellation and diagnostics; no preparation,
selected route or send is retried. Watch refreshes explicitly,
shows ordered revision changes and exits after the requested number of
seconds or Ctrl+C. Listen/send prompt for an index from the current
invocation's snapshot. Choose only a known fixture or intentional device
and group. Empty input cancels; an invalid index, direction or group is
refused. No stale index from an earlier run is accepted as identity. Listen
prints ordered exact bytes/group/generation/sequence/ticks/frequency and
terminal reason; it never echoes. Send transmits **one** Program Change
to the chosen output (channel and program are zero-based). It reports
native acceptance or failure, not a delivery guarantee. Watch/list
never open or send. Return codes: 0 normal/canceled, 2 invalid choice or
arguments, 3 MIDI error/unavailability/terminal loss. CLI source-build
convenience uses a ProjectReference; the actual candidate artifact is built
independently from PackageReference.

## Development and qualification

See [packaging and qualification](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/packaging.md)
for staging paths, reproducible build commands, isolated consumer tests,
artifact provenance, provider evidence and manual fixture instructions.
The qualification workflow never pushes to a feed, tags a commit, or creates a
release. See the [1.0.0 release record draft](https://github.com/logiclrd/DQD.MIDI/blob/main/docs/release-1.0.0.md)
for scope, candidate evidence requirements and the manual upload boundary.

