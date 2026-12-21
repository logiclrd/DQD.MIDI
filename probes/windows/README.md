# P1 Windows WinRT MIDI diagnostic

This is a standalone, unpackaged console experiment, not the DQD.MIDI library.
No driver, MIDI Services, MSIX, GUI, or audio device is installed by it.
It sends **nothing** except an explicit `pc` command. Only use that command
with an intentionally selected safe test receiver or external device.
See [the evidence note](../../docs/feasibility/windows.md) for the boundaries
of the conclusions.

## Build and execute (PowerShell, Windows x64)

Install the .NET 10 x64 SDK if not already present. The SDK selects its
Windows SDK targeting package for `net10.0-windows10.0.19041.0`;
restore requires access to the normal NuGet feeds. No Visual Studio, native
compiler, or Windows App SDK is assumed.

```powershell
Push-Location probes/windows # selects the probe-local .NET 10 SDK policy
dotnet --info
dotnet build WindowsProbe.csproj -c Release -r win-x64 --self-contained false
dotnet run --project WindowsProbe.csproj -c Release -r win-x64 --no-build -- --self-test
dotnet run --project WindowsProbe.csproj -c Release -r win-x64 --no-build -- --smoke
dotnet run --project WindowsProbe.csproj -c Release -r win-x64 --no-build
Pop-Location
```

Use `win-arm64` instead of `win-x64` to build on an arm64 SDK or cross-target;
runtime qualification needs native Windows on arm64. Record `dotnet --info`,
probe header (OS build, package status, architecture, runtime, tick frequency),
and targeting package version from `probes/windows/obj/project.assets.json`
(`Microsoft.Windows.SDK.NET.Ref`). No supported OS floor is established by
the experimental TFM.

With a directly attached console, the probe presents an independent log scroll
region with indented JSON and a reserved command entry line. A dedicated
blocking input reader feeds an asynchronous command interpreter; an independent
buffered writer produces trace output. With redirected input or output, or in
`--smoke`, the probe uses ordinary console lines and compact JSON instead
(no cursor positioning). In PowerShell, optionally pipe output through
`Tee-Object -FilePath "$env:TEMP\dqd-midi-p1.log"` to capture a machine-readable
trace. Do not commit the raw trace: device IDs may include locally identifying
serial numbers; redact consistently when reporting while preserving
equality/inequality and direction.

`--self-test` checks local policy only; `--smoke` attempts real selector
activation, both independent watcher starts, initial enumeration and stops; it
does not open or send. The smoke process exits nonzero on startup, timeout,
abortion, or teardown errors. Empty inventory with completed enumeration
is distinct from a watcher failure. The interactive session may be used even
if one direction fails. It has no UI dispatcher; quit/EOF is orderly teardown
(Ctrl+C/forced termination is not a teardown test). Trace output is diagnostic
and deliberately allocates; keep sessions finite.

## Command and trace reference

| Command | Behavior |
| --- | --- |
| `wait`, `list` | Wait up to 20 seconds for initial inventory; log current endpoints and all connection histories. |
| `brief` | Compact endpoint tokens, names and full IDs; live connection IDs only. Use `list` for complete properties and history. |
| `open TOKEN [PRE_MS [POST_MS]]` | Select the exact process-local presence token immediately; start asynchronous attempt, with optional delays before the native call and after the returned result. |
| `jobs`, `join` | Count pending open/stress jobs; wait for them to finish (does not stop watchers). |
| `pc CONNECTION CHANNEL PROGRAM` | Explicit validated Program Change on that specific live output connection; zero-based parameters. |
| `close CONNECTION` | Retire connection, unregister receive handler, dispose native port; never reopen. |
| `stress TOKEN COUNT HOLD_MS` | Repeat open/close of a captured input selection in background, hold each connection for given duration; no MIDI sends; complete count and duration reported. |
| `delay-remove MS` | Synthetic experiment only: hold the Removed callback before it updates bookkeeping. Default 0; reset with `delay-remove 0`. |
| `hold-remove in`, `hold-remove out` | Synthetic experiment only: suspend Removed callbacks for one direction before state mutation until explicit release. Arm before removing the fixture. |
| `release-remove in`, `release-remove out` | Resume held removal callbacks and disarm that direction. Stop/quit/EOF also release their held directions automatically. |
| `stop in`, `stop out` | Permanently retire one direction and close its ports. Other watcher/ports remain active. |
| `stop`, `quit` | Retire all directions and ports, wait for pending opens to finish and dispose any rejected candidates; quit exits. |

Numbers in the token and connection columns of trace entries are stable,
separate counters in this process, not display ordinals, and must not be reused
in another process. Replace placeholders in commands below with these numbers.
`selected` logs direction + full ID + presence before any delay. Each
`open-attempt` has an attempt ID; `open-native-call` precedes invocation and
`open-native-result` records returned ID and earliest managed continuation
tick. `open-published` alone publishes the connection. A same-ID result is
not proof of the same underlying incarnation. `send-api-accepted` means only
that the native call returned normally and the local observation was still
current, not delivery. `send-raced-terminal` records ambiguous acceptance
if local loss was observed during the call. `terminal` occurs once per
connection; `close-completed` means native dispose/unsubscribe returned
normally. A `suppressed-receive` is not delivered data; it logs a racing or
pre-publication callback rejected by the probe. When a port is lost, the
probe holds the old object until `close`/stop to observe late native
callbacks, but gates all sends and delivered receives immediately.

Each event has trace sequence and monotonic `tick` (Stopwatch units);
`ingress` is captured on entry for native callbacks, or continuation entry
for open result. `receive` includes connection-local sequence, immutable
hex status/data and WinRT-relative ticks for comparison. Equal timestamps,
repeated hex values and per-connection sequence numbers must be distinguishable.
Trace order means local serialization order, not causal native order; compare
ingress ticks too. The probe does not assume WinRT does not buffer messages.
Do not use forced process termination as a passing shutdown test.

## Manual qualification

Record each actual test outcome (pass/fail/unavailable/partial), OS build,
provider + provider version (physical USB class/device or existing loopback),
counts and key trace facts. An independent receiver is particularly important
for output and race tests; do not install a driver just to get a green test.
No ports in either direction is a legitimate T1/T8 observation, not I/O proof.

* **P1-T1**: Run the exact build, self-test and smoke commands above. Confirm
  process X64, no package identity (15700), RoInitialize 0/1, selector and
  both watcher starts, completed enumerations, stopped events and successful
  shutdown. If one fails, preserve exception/HRESULT or timeout and state.
  SDK/target/runtime versions from commands/header. No neutral-TFM proof.
* **P1-T2**: Interactive `wait`, `list`; attach/remove an unrelated device,
  then `list` again. Capture Added/Updated/Removed and generation changes,
  Unicode names, full IDs/directions and unchanged tokens for unrelated
  endpoints; try two identically named ports if available. Rename or disable
  a virtual port if supported; record whether the OS produces Updated or
  remove/add. Inputs and outputs may have unrelated IDs; don't pair them by name.
* **P1-T3**: `open INPUT_TOKEN`, `join`. From an independent source feed
  these raw bytes (one logical MIDI message each), using a suitable virtual
  loopback or controller that can emit exact bytes:
  `80 3C 40`, `90 3C 7F`, `9F 3C 00`, `AF 3C 22`,
  `B0 01 32`, `C0 00`, `CF 7F`, `DF 12`, `EF 12 65`.
  Send at least 20 identical `90 3C 40` messages; compare observed count,
  exact status/data and strictly increasing connection sequence. Record order
  and ticks (same ticks are allowed; compare any out-of-order ingress).
  Test source bytes must be independently established, not inferred from
  receiver output; distinguish physical partial coverage.
* **P1-T4**: With input closed, deliberately select safe output:
  `open OUTPUT_TOKEN`, `join`, then `pc OUTPUT_CONNECTION 0 0` and
  `pc OUTPUT_CONNECTION 15 127`. Independent receiver must report C0 00
  and CF 7F only. Try `pc OUTPUT_CONNECTION 16 0`, `pc OUTPUT_CONNECTION 0 128`,
  `pc OUTPUT_CONNECTION -1 0`, `pc OUTPUT_CONNECTION 0 -1`: command errors,
  no native-call record or observed message. Try an unknown connection and
  an input connection: rejected. Compare receiver before, during and after
  open/close for any unsolicited traffic.
* **P1-T5**: Open input and output and, if possible, a device independent
  of the one being removed. Note old tokens and connection IDs. Unplug
  selected endpoint, wait for the Removed/terminal events; attempt old
  `open TOKEN` and old `pc CONNECTION 0 0` (rejected, never redirected).
  Reattach and `list`; compare full ID and generation; old token remains
  rejected; new token needs explicit open with fresh connection. Check that
  independent traffic and watcher continue, and whether old native input
  produces suppressed callbacks. If OS changes ID, report same-ID reuse not
  exercised. Close retired handles explicitly.
* **P1-T6**: Use an intentionally safe lab fixture and independent receiver.
  First try `open TOKEN 5000 0` and remove during pre-delay; expect
  open-rejected-before-native when removal was observed. Then try
  `open TOKEN 0 5000`, unplug/replug after open-native-result but before
  publication; expect native result followed by local rejection if removal
  observed. These are guard tests, **not** evidence of removal during
  FromIdAsync. Repeat `open TOKEN 0 0` while physically/virtually removing
  and reappearing, ideally reusing same ID; close each published connection.
  Compare removal/ingress/returned-ID and result ticks; count attempts and
  categorize null/error, before/after rejection, publication and actual
  native interval overlap. Record whether native open overlap was induced.
  Where safe, try `delay-remove 3000`, repeat and independently observe
  output on both old and replacement receivers; first compare `pc` only
  when explicitly selected and safe. This intentionally delays **local**
  watcher delivery; results are conditional and not typical timing.
  For slow remote desktop/control, use two probe processes and
  `delay-remove 0`, then `hold-remove out` on the sender before deleting the
  selected isolated virtual port. The sender must log `synthetic-remove-held`
  for the original ID. The independent receiver (no hold) observes removal
  and recreation; use `brief` to find and explicitly open its replacement
  input. If the native output ID was reused, attempt open with the old
  sender token and, only if published and both possible targets are safe
  loopbacks, explicitly send a distinctive PC. Compare delivery against both
  receivers and ingress times. `release-remove out` resumes sender processing;
  do not leave the hold armed. The held callback blocks before its state lock,
  not an OS guarantee; its same-direction later notifications may be queued.
  Manual hold takes precedence over the timed delay for a captured hold epoch.
  Stop/quit/EOF disarm held directions before native watcher-stop waits.
  Confirm release and stop behavior separately; self-test verifies hold epoch
  semantics only, not native watcher behavior.
  Reset `delay-remove 0`. If any suspicious output reaches a replacement,
  record it immediately and stop the experiment. Same ID alone cannot
  prove no misrouting; if no controlled replacement or late natural
  delivery was induced, leave the race unverified.
* **P1-T7**: While external traffic continues, run
  `stress INPUT_TOKEN 100 100`, then `join`; expect 100 closes with
  distinct connection generations and no delivered receives after a
  connection terminal, no crash or hang. Record completed count/runtime.
  Open again, close while receiving, reopen explicitly and compare. Open
  safe independent output and exercise explicit close, then old `pc`
  must reject. While input traffic and an `open TOKEN 0 5000` are ongoing,
  `stop in` (other direction should remain active), then `stop`; wait for
  completed stop and join, inspect suppressed callbacks and late open
  rejection. Old token/open/send must reject. Repeat context stop with
  active watcher traffic if possible. Record any timeout or dispose errors;
  no claim that native ports guarantee callback quiescence on dispose.
* **P1-T8**: Try smoke with no hardware (built-in virtual endpoints may
  remain); report exact count vs failure. With unavailable/disabled,
  removed or stopped endpoints attempt open/PC via prior token and inspect
  local rejection. Attempt native-open failure by dropping endpoint during
  actual FromIdAsync or using an externally occupied device if possible.
  Attempt native-send failure by deliberately sending only to the selected
  safe fixture around removal, before the watcher has applied loss; after
  observed loss normal PC must reject with no native call. Record exception
  status including RO_E_CLOSED (if exposed), null returns, or inability to
  induce the path, never fabricate. A delayed/in-flight operation that
  hangs is a failure: record last trace and terminate if necessary.

The P1 decision must distinguish guard tests, actual native timing, synthetic
delay tests, and independent delivery observations. Do not infer guarantees
from successful compilation, an empty inventory, or inability to reproduce
same-ID reuse.
