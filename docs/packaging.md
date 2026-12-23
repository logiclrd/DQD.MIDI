# Production staging and package qualification (Q1)

This is the release-candidate pipeline, not release authorization. The package
will contain exactly `lib/net10.0/DQD.MIDI.dll`, README and MIT license, NuGet
metadata, and the following production native files:

| RID | Asset |
|---|---|
| win-x64 | runtimes/win-x64/native/DQD.MIDI.Native.dll |
| win-arm64 | runtimes/win-arm64/native/DQD.MIDI.Native.dll |
| linux-x64 | runtimes/linux-x64/native/libDQD.MIDI.Native.so |
| linux-arm64 | runtimes/linux-arm64/native/libDQD.MIDI.Native.so |
| osx-x64 | runtimes/osx-x64/native/libDQD.MIDI.Native.dylib |
| osx-arm64 | runtimes/osx-arm64/native/libDQD.MIDI.Native.dylib |

The six producing hosts build only the existing production CMake target in
Release; no binaries committed to Git. Their manifests record source SHA,
candidate version, workflow run/attempt ID, host/runner image, compiler and
target configuration, SHA256, architecture and real symbol/linkage inspection.
The sole bootstrap is invoked by build tooling to verify the complete v3
table, flags zero, without initializing a provider. That is a build check,
not a runtime resolver. The aggregate inspects the actual headers, exact
paths, manifests and hashes; no test shim is allowed. Actual independent
consumer loader negotiation is a separate test. SDK and native tools are
subject to the selected GitHub runner images (Ubuntu 24.04, VS toolchains,
macOS 15 SDK); Python 3.12 and .NET 10.0.x are selected. Record actual versions,
not a promise of bit-for-bit reproduction across toolchain/image updates.

The provisional macOS build target is 11.0 (not a promise that .NET 10 or
provider APIs support all older OS versions); optional manager access is
availability guarded. Native inspection records actual Mach-O LC_BUILD_VERSION,
undefined/imported symbols incl. weak imports, frameworks and install name.
Windows links static MSVC runtime and uses system WinRT/COM imports; PE
architecture and imports/exports recorded; dynamic VC runtime prohibited.
Linux inspection records ELF DT_NEEDED, version requirements (GLIBC,
GLIBCXX, CXXABI and ALSA as applicable), actual loader dependencies, and
prohibits build RPATH/RUNPATH. These values are necessary but not sufficient
to establish a distro/OS floor. Initial candidate is built on the already
qualified Ubuntu 24.04 runners. Review the actual symbol floors before R1;
if unnecessarily restrictive, qualify an older compatible build baseline
rather than assuming compatibility with older host systems. No system
dependencies are bundled. No native headers, test/probe/peer binaries,
build targets or install scripts enter the package.

## Reproduce a candidate

On each matching native host use a clean, identical source checkout (Git
tracked files must be clean). Build inputs include CMake, native compiler,
Python 3.12, ALSA development headers on Linux; system SDK on Windows/macOS.
From the root, with the same explicit VERSION, SHA and BUILD_ID on all hosts:

```sh
python build/package.py native /absolute/fresh/stage VERSION SHA BUILD_ID --rid linux-x64 --work /absolute/fresh/native-build
```

Repeat the command on the other five matching architectures/OSs with the
correct RID. Combine the six stage directories by merging their relative
paths without overwriting anything. Complete stage contains exactly the six
native paths above and manifests/RID.json (six files). Use a fresh output
outside the source tree, and .NET 10 SDK:

```sh
python build/package.py validate /absolute/combined/stage VERSION SHA BUILD_ID
python build/stage_negative.py /absolute/combined/stage VERSION SHA BUILD_ID
python build/package.py pack /absolute/combined/stage VERSION SHA BUILD_ID --output /absolute/fresh/feed
```

The pack wrapper invokes ordinary dotnet pack with explicit asset root,
version, source and build ID; an incomplete standalone dotnet pack is
an error. Regular source builds/tests do not require staging. The wrapper
checks the resulting ZIP/nuspec and emits qualification.json with package,
managed and native hashes/evidence. Only one actual nupkg is emitted; no
feed pushes. Treat artifacts from a canceled/failed/missing job as missing.
The Q1 candidate workflow derives VERSION as
`0.0.0-q1.RUN_ID.RUN_ATTEMPT.gSHA12`; this is not a stable release version
decision. All jobs check out the explicit PR head SHA (or dispatch SHA).
Artifact names: `q1-native-BUILD_ID-RID`, `q1-candidate-BUILD_ID`,
`q1-consumer-BUILD_ID-RUNNER`, `q1-consumer-log-BUILD_ID-RUNNER`.

## Independent test

```sh
python build/consumer.py /absolute/feed /absolute/fresh/consumer
```

This builds clean source copies in a temporary directory outside source
and build output, with an exact PackageReference, separate cache, source
mapping (DQD.MIDI exclusively local, normal .NET runtime pack source for
other IDs), warnings as errors, and validates resolved and deployed hashes,
deps and architecture. Framework-dependent and self-contained RID publishes
are separate; launch native apphosts from a different CWD with no loader path
override. Self-contained output contains its runtime. No manual production
native copy or source project reference. Negative fresh processes substitute
only deliberately faulty files into disposable publish copies (missing,
opposite architecture, incompatible ABI, missing export, unresolved dependency,
test-flag shim). No global system alterations. The fixture projects and native
build tools are qualification-only, not consumer requirements.

The package job builds the diagnostic from the very same candidate via
PackageReference. It repeats ordinary B virtual suites recompiled as independent
package consumers, excludes Mac collectible custom-resolver tests from those
package projects (still mandatory in normal B CI), and adds an actual
separate Mac fixture CLI exercise. Linux explicit exit 77 means actual
sequencer unavailable, ABI negotiation and structured provider failure proved
but native I/O not executed. Windows hosted smoke needs no loopMIDI and does
not claim traffic without it. Mac independent virtual peers use CoreMIDI in
another process. Diagnostic PC send/receive tests target those exact current
fixtures only. No test opens arbitrary real discovered ports.

### Minimal desktop follow-up using prepublished output (no SDK needed)

After the package workflow succeeds, download the matching consumer artifact
from that specific successful run. Extract the complete directories. Verify
the candidate version/source and native hashes in qualification.json against
the candidate artifact. Use a CWD other than the extracted output; on Linux
restore executable bits if the ZIP transport discarded them:

```sh
chmod +x /path/to/consumer/peer-consumer/PackagedPeerConsumer
/path/to/consumer/peer-consumer/PackagedPeerConsumer --prepare-first
/path/to/consumer/peer-consumer/PackagedPeerConsumer
```

Linux expects accessible /dev/snd/seq and libasound.so.2, existing independent
ALSA peer shared library in that qualification directory, no physical MIDI
keyboard required. Exit 0 with B1 assertion logs is actual package exchange;
exit 77 is missing sequencer, not exchange.

Windows PowerShell with previously used loopMIDI on the native desktop:
start with the two unique fixture names absent, follow prompts to create,
remove and recreate the explicitly named virtual ports (see
[Windows backend qualification](backends/windows.md#reproducible-qualification)):

```powershell
& C:\path\to\consumer\peer-consumer\PackagedPeerConsumer.exe --prepare-first
& C:\path\to\consumer\peer-consumer\PackagedPeerConsumer.exe 'DQD Test A' 'DQD Test B' --interactive
```

Do not connect the fixtures to an unrelated physical synth. Read B2 assertions,
record exit code and stdout/stderr. For CLI manual checks use a controllable
virtual source/sink only and the same commands in README. Watch with a
fixture added/removed while running, listen and send against the selected
observations (never loop back automatically), verify exact bytes independently,
remove selected input while listening, and Ctrl+C on a second watch. On
macOS the hosted CLI tests use the real native main service and peer; no
additional physical hardware needed.

## Evidence ledger

Status below is the implementation baseline: Q1 CI must supply actual
candidate-specific evidence. Record version, exact source/run, artifact
hashes, per-job results and logs in PR #7 and the Completion Report; do not
convert these pending rows into passes before execution.

| Test | Planned/implemented verification | Status before candidate CI |
|---|---|---|
| T1 | Six native Release builds, header/export/dependency/bootstrap manifest | Pending all six |
| T2 | Real ZIP/nuspec/hash and direct pack gate adversarial stage | Pending |
| T3 | Fresh PackageReference, FDD/SCD selected RID/managed hashes and deps | Pending all six |
| T4 | Real apphost, optional availability, recreate/Refresh, Mac host prep | Pending all six (Mac additionally 26) |
| T5 | Isolated negative loader/ABI/test flag and actual provider failure | Pending; unsupported OS/arch not claimed |
| T6 | B public independent virtual peer suites recompiled from package, real bytes and topology | Pending; Windows/Linux desktop follow-up if host lacks fixture |
| T7 | B peer 100-cycle/resource evidence and package repetition, timing/idle | Pending; native callback ticket counts from prior B and regression CI, not direct package introspection |
| T8 | Public CLI with candidate, list/watch/validation and Mac actual peer listen/send/removal/Ctrl+C | Pending; manual Linux/Windows CLI if provider/fixtures unavailable |
| T9 | Existing CI and final package evidence/consumer docs | Pending |

Distinct prior evidence (not evidence that this package works): exact B3
substantive head b7bc3f2e600fefe34b275acabc96c18b3c5b9221,
[Mac four provider jobs](https://github.com/logiclrd/DQD.MIDI/actions/runs/51215269106),
[common six](https://github.com/logiclrd/DQD.MIDI/actions/runs/51215269008),
[first-client gate](https://github.com/logiclrd/DQD.MIDI/actions/runs/51215268982),
[Linux](https://github.com/logiclrd/DQD.MIDI/actions/runs/51215268971),
[Windows](https://github.com/logiclrd/DQD.MIDI/actions/runs/51215268998).
Prior Linux and Windows x64 real virtual desktop exchange, both Mac
architectures 15/26 hosted real peer exchange and resources, common
controlled logic, native fault injections and accepted gaps are detailed in
the backend docs and [arc issue](https://github.com/logiclrd/DQD.MIDI/issues/1).
No Q1 physical I/O, older OS, standalone unsupported OS or rare native
provider recovery claim. Canceled runs are not executed tests. No unsupported
consumer initialization/restart/retry semantics changed in Q1.
