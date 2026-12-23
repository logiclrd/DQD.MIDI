# Production staging, package qualification and manual release

This is the release-candidate pipeline, not release authorization. The package
contains exactly `lib/net10.0/DQD.MIDI.dll`, the consumer README
(`docs/nuget/README.md` packed at root as `README.md`), the MIT license,
NuGet metadata, and the following production native files:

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
candidate version, release tag (for stable versions), workflow run/attempt ID, host/runner image, compiler and
target configuration, SHA256, architecture and real symbol/linkage inspection.
The sole bootstrap is invoked by build tooling to verify the complete v3
table, flags zero, without initializing a provider. That is a build check,
not a runtime resolver. The aggregate inspects the actual headers, exact
paths, manifests and hashes; no test shim is allowed. Actual independent
consumer loader negotiation is a separate test. SDK and native tools are
subject to the selected GitHub runner images (Ubuntu 24.04, VS toolchains,
macOS 15 SDK); Python 3.12 and .NET 10.0.x are selected. Record actual versions,
not a promise of bit-for-bit reproduction across toolchain/image updates.

The macOS build target is 11.0 (not a promise that .NET 10 or
provider APIs support all older OS versions); optional manager access is
availability guarded. Native inspection records actual Mach-O LC_BUILD_VERSION,
undefined/imported symbols incl. weak imports, frameworks and install name.
Windows links static MSVC runtime and uses system WinRT/COM imports; PE
architecture and imports/exports recorded; dynamic VC runtime prohibited.
Linux inspection records ELF DT_NEEDED, version requirements (GLIBC,
GLIBCXX, CXXABI and ALSA as applicable), actual loader dependencies, and
prohibits build RPATH/RUNPATH. These values are necessary but not sufficient
to establish a distro/OS floor. Q1 both Ubuntu 24.04 producers directly need GLIBC_2.17, GLIBCXX_3.4.30,
CXXABI_1.3.9 and ALSA_0.9 (highest of each family). Direct libraries are
libasound.so.2, libstdc++.so.6, libc.so.6, plus ld-linux-aarch64.so.1 on
ARM64. The release pipeline checks these dependency names and ceilings against actual stable
producer evidence; a difference requiring higher symbols or other libraries
blocks release and needs review, not an automatic new floor. The agreed
tested host matrix is unchanged; no broader distro support is claimed. No system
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
Ordinary PR and branch dispatch without a release tag derive VERSION as
`0.0.0-q1.RUN_ID.RUN_ATTEMPT.gSHA12`. All jobs check out the explicit PR
head SHA (not synthetic merge commit) or dispatch SHA. Artifacts use
`q1-native-BUILD_ID-RID`, `q1-candidate-BUILD_ID`,
`q1-consumer-BUILD_ID-RUNNER-attempt-N`, `q1-consumer-log-BUILD_ID-RUNNER-attempt-N`.
No stable version is selected by default.

## Stable candidates from release tags

The maintainer (`logiclrd`) creates a tag on the exact reviewed commit
containing the release pipeline. Tags have the canonical stable version format
`release-MAJOR.MINOR.PATCH` (e.g. `release-1.0.0` or `release-1.2.3`),
with no leading zeros, prerelease suffix or build metadata. Use a lightweight
or annotated Git tag. The tag is the only release identity input: it determines
both the version and the source commit. Do not move or reuse release tags.

For example, once the new release source is ready:

```sh
git tag -a release-1.0.0 -m "DQD.MIDI 1.0.0" <reviewed-commit>
git push origin refs/tags/release-1.0.0
```

In [Production package and independent consumers](https://github.com/logiclrd/DQD.MIDI/actions/workflows/package-qualification.yml),
select a branch containing the tag-aware workflow (normally `main`) and enter
`release-1.0.0` in the `release_tag` field. The selected branch is used for
identity tooling only; the package jobs build the tag's exact peeled commit,
not the branch head. Alternatively, dispatch directly on the tag and leave
the input blank:

```sh
gh workflow run package-qualification.yml --repo logiclrd/DQD.MIDI --ref release-1.0.0
# Equivalent using the optional input:
gh workflow run package-qualification.yml --repo logiclrd/DQD.MIDI --ref main -f release_tag=release-1.0.0
```

Tag creation alone does not run this package workflow or publish anything.
The identity job fetches tags, validates the release tag, resolves it to a
commit, and records the version and exact source SHA for all downstream
jobs. Tags pointing at non-commits, missing or malformed tags, conflicting tag
inputs, and direct tag dispatches whose fetched tag disagrees with the event
commit are rejected. Stable dispatch remains restricted to the maintainer
in the release repository. A branch dispatch with no tag remains ordinary
prerelease qualification; PRs never select a stable version.

Partial reruns retain the identity job's logical build ID and exact source
and may complete missing artifacts or retry consumers. A full rerun creates
a new logical build ID. Native and candidate artifact names remain immutable:
if a retry would replace an already uploaded native or candidate, start a
full rerun instead. Consumer evidence is named by execution attempt. Every
consumer sees the same candidate identity and bytes, verified via manifest
and cache/deployment hashes. Stable assembly version must match the three
tag components with a fourth component of zero, and informational version
includes the source. Keep the tag immutable, including between full reruns,
and verify its peeled commit against the candidate before upload.

Pack emits `release-VERSION-candidate-RUN_ID.RUN_ATTEMPT` (30-day retention),
containing only `DQD.MIDI.VERSION.nupkg` and `qualification.json`. Manifest
records release tag, source, version, build ID, size, nupkg SHA256, managed
SDK/toolchain and managed/native digests, native host/compiler/ABI/inspection
details. The pack summary includes artifact ID/link and hashes. Stable native
and consumer names replace the ordinary `q1-` prefix with `release-VERSION-`.
Optional presentation metadata (e.g. project URL, title and tags) can be
changed or omitted in the project file; the package ID, version, MIT license,
README, Git repository/source and exact binary payload remain checked.
**Pack success alone is not qualification.** Wait for six producers, pack,
eight consumers and relevant exact-source regressions to succeed. Check
run/attempt, source and expiry on GitHub and compare the actual nupkg SHA256
(not Actions ZIP digest) with the manifest. Keep the candidate immutable.

## Manual upload and public-feed verification

Confirm the package ID/version is not occupied on NuGet.org; any conflict is
a blocker. Verify that the existing release tag still points to the exact
commit in qualification.json. Once qualification is verified and upload
authorized, download the exact artifact,
extract the nupkg and manifest, and compare the nupkg SHA256 (`sha256sum`
on Linux, `shasum -a 256` on macOS, `Get-FileHash -Algorithm SHA256` on
Windows). Submit that exact file via the signed-in NuGet.org
[Upload page](https://www.nuget.org/packages/manage/upload); confirm ID,
version and metadata. Never repack, replace or use skip-duplicate to mask a
collision.

After publication/indexing retrieve the exact public package, using no
candidate source or old cache. Repository signing may change the container
bytes. Check ID, version, repository commit and all seven binary entry SHA256
digests against the stable manifest (do not require the signed nupkg's
whole-file hash to match the unsigned submission). For example, after
downloading the public nupkg and matching release-tag qualification.json
(the 1.0.0 examples below use the selected release version):

```sh
python build/verify_published.py /path/to/public/DQD.MIDI.1.0.0.nupkg /path/to/qualification.json
```

Then create a fresh independent net10.0 executable with exactly
`<PackageReference Include="DQD.MIDI" Version="[1.0.0]" />`, no
ProjectReference or native copy. Use a new NuGet.Config containing
`<packageSources><clear/><add key="public" value="https://api.nuget.org/v3/index.json"/></packageSources>`
inside its configuration root, and restore into a new empty cache:

```sh
dotnet restore --configfile NuGet.Config --packages /absolute/new/cache -r linux-x64 -p:SelfContained=true
dotnet publish --no-restore -c Release -r linux-x64 --self-contained true -o /absolute/new/publish
```

For public smoke use the version-matched `tests/package/Smoke.cs`,
`tools/DQD.MIDI.Diagnostic/MainHost.cs` and `StartupRetry.cs` as independent
source files; enable nullable, implicit usings and warnings-as-errors.
Compare resolved and deployed binary hashes to the manifest; launch
from a different directory on the matching host with arguments
`1.0.0 positive self-contained SHA` (SHA is exact source, replace the RID as
needed; actual-main and structured provider behavior are exercised by Smoke).
Record actual public listing/restore and smoke; repeat on suitable available
hosts. Arc Direction owns this verification and the release record; no
automation uploads, creates a tag or GitHub Release, or uses publisher
credentials.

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

The exact [Q1 run 51233127185](https://github.com/logiclrd/DQD.MIDI/actions/runs/51233127185)
passed all six producers, aggregate packaging and all eight independent
consumer jobs. [Artifact 17622220572](https://github.com/logiclrd/DQD.MIDI/actions/runs/51233127185/artifacts/17622220572)
is **prerelease evidence only**, not the stable upload.
Version `0.0.0-q1.51233127185.1.gbfc576e9e78c`, exact source
`bfc576e9e78c97f53695a2067cf2ed0935a084d6`, build `51233127185.1`,
nupkg SHA256 `92c54097529dbe6b93c326d981c868ee9e613b399cbc3dff67f3c811c701ad5f`.
Full native and managed digests, compiler and runtime inspections are in the
candidate's qualification.json. The Q1 baseline and actual qualification
are recorded in [PR #7](https://github.com/logiclrd/DQD.MIDI/pull/7) and the
[arc issue](https://github.com/logiclrd/DQD.MIDI/issues/1).

| Q1 test | Actual outcome |
|---|---|
| T1/T2 | Six actual production builds, complete ABI v3 flag-zero bootstrap, exact stage/ZIP/nuspec and adversarial pack refusals PASS. |
| T3–T5 | All six RID FDD/SCD plus macOS 26 both architectures: real independent package load, correct deployed hashes, actual runtime and all isolated negative loader/ABI cases PASS. |
| T6/T7 | macOS 15/26 x64/arm64 actual B3 independent virtual traffic and lifecycle/repetition; Linux/Windows x64 actual user-desktop package peer exchange and lifecycle PASS. Linux CI actual ALSA absent (exit 77, no I/O); Windows CI available inventory only. ARM64 Linux/Windows no actual peer traffic. |
| T8 | CLI validation/startup retry policy all eight; actual independent CLI peer and loss/Ctrl+C on four Mac jobs; user confirmed prescribed CLI checks on Linux/Windows x64. |
| T9 | Exact-head regressions PASS; no public release. |

User desktop Q1 evidence: Linux Ubuntu 26.04 x64 .NET 10.0.15 ALSA 1.2.15.3
(B1-T1–T8, 2,688 assertions), Windows 10 19045 x64 .NET 10.0.16
(B2-T1–T5/T7/T8, 1,422 assertions). Both ran prepublished package-only
peer consumers, with successful CLI tests as specified. The hosted Q1
matching runtime .NET 10.0.15/16; Mac producers 15.8.3 SDK 15.5, Mac
consumer hosts 15/26 on each architecture. Windows producers 26100 x64
and 26200 ARM64. Linux producers/consumers Ubuntu 24.04. These are tested
configurations, not supported-minimum claims. Q1 actual regression runs:
[common](https://github.com/logiclrd/DQD.MIDI/actions/runs/51233127218),
[Linux](https://github.com/logiclrd/DQD.MIDI/actions/runs/51233127268),
[Windows](https://github.com/logiclrd/DQD.MIDI/actions/runs/51233127231),
[Mac](https://github.com/logiclrd/DQD.MIDI/actions/runs/51233127164),
[first-client](https://github.com/logiclrd/DQD.MIDI/actions/runs/51233127166).
Prior native fault tests and accepted limitations are in the backend docs.

R1 stable qualification is a separate run, not implied by Q1 success.
No production transport change is intended. Do not repeat the full user
desktop suite solely for metadata/workflow/docs changes, but do not label
Q1 desktop tests as tests of 1.0.0. The initial branch-based R1 candidate is
historical evidence only after the tag-based rebuild. Record the final tagged
stable run/attempt, artifact/expiry, exact tag/source and hashes, and
consumer/regression outcomes in the release record (not a post-build source edit). Physical
device, ARM64 Linux/Windows virtual peer exchange, older OS, rare actual
provider recovery, NativeAOT, trimming and single-file remain unqualified.
A skipped/canceled/never-executed job is not a pass.
