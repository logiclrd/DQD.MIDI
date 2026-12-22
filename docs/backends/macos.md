# macOS CoreMIDI backend — B3 history and host contract

The following historical checkpoint is not P3 requalification or ordinary
managed public-API qualification. The prior external first-client compatibility
gate was genuinely failed; the subsequent Arc Direction decision narrows the
supported host contract, not the historical result.

## Supported host process contract (ratified continuation)

On macOS, the application must explicitly call
`MidiContext.TryInitializeProcess()` before any other same-process integration
initializes or independently uses CoreMIDI. After preparation, use DQD.MIDI
exclusively in that process for its lifetime, including dependencies.
Other processes, system services, drivers and hardware are unaffected.
The library cannot verify that the application has honored this contract;
violations may yield undetectably stale observations. Mixed use is unsupported
even when a separately serviced prior owner happens to work. Successful
preparation means the library established its own anchor, not that its caller
honored the contract or that future context/endpoint availability is guaranteed.
Ordinary `TryCreate()` is required to reject an unprepared process distinctly,
without activation. Windows/Linux retain ordinary no-preparation creation.
See [transport contract](../transport.md) and [private ABI](../native-abi.md).

The continuing native first-client test preserves the three isolated
scenarios and resumed-loop control. Library-first is required to deliver
actual history. The formerly blocking unserviced external-first scenario is
characterization: exit 78 now requires successful resumed-loop delivery of
both exact Add and Remove pairs; missing/invalid resumed evidence fails.
A future OS may deliver notifications even before servicing that loop
(exit 0); this does not broaden the supported contract. The serviced prior
owner remains a positive control.

## Prior-first-client compatibility gate

B3 requires authoritative notification history without an application pump.
Before implementing the production observer, we exercised the proposed
private, continuously serviced CFRunLoop with an independently owned prior
client, as well as the library-first control. Test-only
`tests/macos/first_client_gate.mm` installs a keepalive CFRunLoopSource and
waits for entry into the loop. There is no enumeration-based history inference,
periodic poll or main-thread pump. A separate peer client creates one isolated
protocol-1 source and destination; the trace waits for the exact Add and Remove
refs, with 5-second deadlines, checking independent enumeration before and
after removal. In the deliberately unserviced case, after the two deadlines
the prior owner's loop is serviced as a distinguishing positive control.
No physical destination is used or MIDI event sent. Only test-created virtual
endpoints are disposed; the clients are left alive until process exit.

[CI 50970966998](https://github.com/logiclrd/DQD.MIDI/actions/runs/50970966998)
tested head `2d6aa8db281754bc711bf285f0c797d1d54b16b3` (PR merge checkout
`d2f8952b5558482ab0b8d861b33c516ab5736ce8`), with native Mach-O arm64 and
x86_64 executables; both macOS 15.8.3 build 24H241, Darwin 24.6.0, SDK 15.5,
Apple clang 17.0.0 (clang-1700.0.13.5), provisional deployment target 11.0.
Warnings-as-errors build succeeded on both. This is a native-only test; no
.NET runtime or Stopwatch measurement is asserted.

| Scenario | ARM64 | Intel |
| --- | --- | --- |
| Library-style observer first, private loop serviced | 2 Add and 2 Remove, observer-owner thread (6164), exit 0 | 2 Add and 2 Remove, observer-owner thread (16323), exit 0 |
| External client first, its separate loop serviced | 2 Add and 2 Remove, external-owner thread (6207), exit 0 | 2 Add and 2 Remove, external-owner thread (16368), exit 0 |
| External client first, its loop deliberately unserviced; observer loop serviced | 0 Add, 0 Remove within separate 5-second waits; both records of each kind subsequently delivered on external-owner thread (6222) on servicing; exit 78 | same; subsequently delivered on external-owner thread (16408); exit 78 |

All CoreMIDI client/virtual-endpoint creation and endpoint disposal statuses
were zero, and both fixtures were enumerated while present and absent after
disposal, even when the observer received **no** detailed notifications.
No trace overflow or malformed notification was reported. Exact refs:
ARM64 4931626/4931627; Intel 17186858/17186859 in the unserviced scenario.
This is a deliberately blocked architectural gate, not a flaky test or
unavailable provider. The historical workflow failed when any scenario failed, including
exit 78 (prior external initialization incompatibility). The detailed
notifications arrived promptly when the external loop started; hence even
the apparent authoritative empty/final snapshot would conceal the transient
incarnations while it was unserviced.

The results corroborate the historical first-client run-loop dependency;
the current [MIDINotifyBlock](https://developer.apple.com/documentation/coremidi/midinotifyblock)
thread-safety wording does not establish independent delivery. The
[MIDIClientCreate](https://developer.apple.com/documentation/coremidi/midiclientcreate(_:_:_:_:))
callback contract also involves a run loop. No supported public API was
identified to discover the prior first client's run loop, establish that it
is serviced, or transfer notification ownership. These experiments cannot
prove that no alternative exists. A finite startup liveness check would
not guarantee future servicing; no probe endpoint is authorized in production.
A second client, private loop, successful enumeration or absence of errors
cannot establish trustworthy history in this configuration.

**Escalated to Arc Direction before selecting availability semantics.**
Options include an expressly ratified process-initialization precondition
(first CoreMIDI initialization through DQD.MIDI, or independently guaranteed
servicing of a prior first-client loop), with no claim of runtime detection;
or an isolated native helper process with an IPC/lifetime architecture that
would itself need specification and qualification. No polling substitute,
implicit host pump requirement, public contract modification, or native
server manipulation has been implemented.

## SDK group metadata investigation (declarations only)

Both CI SDKs expose the macOS 15.0-gated `MIDIUMPEndpointManager`,
`MIDIUMPEndpoint` and `MIDIUMPFunctionBlock` types. The manager exposes
`UMPEndpoints` and endpoint add/remove/update and function-block update
notifications. Endpoint objects expose exact `MIDISource` and
`MIDIDestination` refs, `MIDIProtocol`, `supportedMIDIProtocols`,
`hasStaticFunctionBlocks` and `functionBlocks`. Function blocks expose
`direction`, `firstGroup`, `totalGroupsSpanned` and `isEnabled`.
The headers describe a discovered cache of MIDI 2.0 subsystem information,
not necessarily complete knowledge of all MIDI 1.0 directional endpoints.
These APIs are candidate optional inputs, not sufficient evidence of
completeness or authoritative event history across both endpoint classes.
They cannot simply replace CoreMIDI add/remove notifications for arbitrary
legacy routes. Runtime discovery, direction orientation, updates, completeness
and weak availability remain unqualified; do not raise the transport floor.

## Portable protocol work

Independent of the gate, a provisional portable protocol-1 UMP codec
(`native/macos/protocol.hpp`) with literal word/byte tests
(`tests/macos/protocol_tests.cpp`) was written while CI was running.
It handles all channel-voice families and group-specific selection; rejects
invalid payload padding, reserved/truncated framing and unexpected MIDI 2
channel voice; skips supported-width non-channel messages. It does not yet
traverse native event lists or publish/capture in a production backend.
Local Linux compiler tests passed 452 assertions with -Wall -Wextra -Werror
and again with ASan/UBSan (leak detection disabled). Not a native I/O result.

## Reproduce

On macOS, in a disposable process with the native service enabled:
```sh
xcrun --sdk macosx clang++ -std=c++17 -Wall -Wextra -Werror -O2 -fblocks \
    -mmacosx-version-min=11.0 tests/macos/first_client_gate.mm \
    -framework CoreMIDI -framework CoreFoundation -o /tmp/b3-first-client
python3 - <<'PY'
import subprocess
for mode in ('library-first', 'external-serviced', 'external-unserviced'):
    try:
        print(mode, subprocess.run(['/tmp/b3-first-client', mode], timeout=60).returncode)
    except subprocess.TimeoutExpired:
        print(mode, 'timeout')
PY
```
Historical evidence: 0, 0, 78; exit 78 represented the failed
architectural gate on the original checkpoint. In the continuation it is an
explicitly excluded-host characterization only when resumed-loop delivery passes. Status 77 means infrastructure unavailable;
other nonzero values or timeout require investigation.

Portable codec:
```sh
c++ -std=c++17 -Wall -Wextra -Werror -Inative/include tests/macos/protocol_tests.cpp -o /tmp/b3-protocol
/tmp/b3-protocol
```

All production B3-T1–T11 coverage remains outstanding, including production
public factory/I/O, history and group authority, native retention/pinning,
teardown, and complete six-RID/other-backend qualification. The native
prerequisite experiment qualifies only the specific first-client scenarios,
not the production API or any universal provider behavior.
