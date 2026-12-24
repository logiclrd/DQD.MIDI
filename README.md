# DQD.MIDI

A neutral, headless .NET 10 library for explicit MIDI 1.0 device input and
output. MIT licensed. DQD.MIDI preserves exact two- and three-byte channel
voice messages, native ingress timestamps in the application's Stopwatch
clock domain, observed endpoint presence and independent connection generations.
It is a transport, not a synthesizer, sequencer editor, scheduler or audio API.

## Using the package

See the [NuGet package README](docs/nuget/README.md) for installation,
supported runtime identifiers and dependencies, initialization, MIDI input/output
examples, endpoint and group semantics, and portable host integration. That document
is embedded as README.md in the package and shown on NuGet.org.

The [transport contract](docs/transport.md) describes the full behavior.

## Release and qualification status

The first stable release is DQD.MIDI 1.0.0. See the
[public package listing](https://www.nuget.org/packages/DQD.MIDI/1.0.0)
when published. Prior to publication, test the exact qualified candidate
from an extracted local feed following the [packaging guide](docs/packaging.md).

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

### Backend qualification notes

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

