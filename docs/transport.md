# Common MIDI 1.0 transport (C1)

This is the neutral contract, not a release. Linux production integration is
described in [Linux backend](backends/linux.md); platform qualification is separate.
The sole managed project targets net10.0. The logical library name is
DQD.MIDI.Native; the runtime resolves it normally. Packaged native assets
are runtimes/{win,linux,osx}-{x64,arm64}/native/ with conventional
.dll, lib*.so or lib*.dylib names; no caller resolver or UI framework dependency.
DQD.ForkPTY uses ordinary resolution and RID asset packaging; unlike its
platform-specific interop classes, this project uses one neutral class.
Packing requires a complete validated six-RID production stage (see [packaging](packaging.md)). The
test-only native table advertises a test flag; public initialization refuses
it. No native call is made merely by loading the assembly.

## Process preparation

Call `MidiContext.TryInitializeProcess(dispatchToMainThread)` at application startup before
independent CoreMIDI use by any component in the process. On macOS this
affirms that DQD.MIDI owns first and exclusive CoreMIDI use for the process
lifetime. This includes dependencies; it does not prohibit other processes,
system services or hardware using CoreMIDI. Mixed same-process use is not
supported, including configurations that happened to work in experiments.
The library cannot verify the affirmation; misuse may yield undetectably stale
native observations. Success does not establish context availability.
Preparation is explicit and idempotent, with no lease or context to dispose.
The native macOS anchor persists across zero contexts until process exit.
`TryCreate()` without successful preparation on macOS fails with
`MidiFailure.ProcessInitializationRequired` (not a test for prior use).
Each context must independently establish trustworthy history.
On macOS 15+ the CoreMIDI UMP endpoint manager requires an actual OS
main-thread execution service and ongoing native main-event-loop service.
Supply an `Action<Action>` which posts the supplied action once to that
thread and returns promptly; the library runs inline if already on that
thread. Missing service is rejected before activating CoreMIDI, even
on main. Off-main preparation waits at most ten seconds after the
dispatcher returns for completion. Concurrent setup returns
`ProcessInitializationInProgress`; it never waits for the other caller.
Throwing, running on a wrong thread, or timing out produces
`MainThreadDispatchFailed`; late/duplicate actions cannot commit.
Once native activation has occurred a failed preparation is fail-closed:
restart the process. The dispatcher is never retained for later use.
An enqueue return is not execution, and successful preparation cannot
verify ongoing native main-loop service. On genuinely older macOS the
optional manager is absent; support not otherwise established is unknown
and no dispatcher is required. The private CoreMIDI worker remains
independent; normal synchronous transport calls do not post or pump main.
CoreMIDI can post metadata notifications outside the OS main thread.
The backend immediately fences affected selections (or temporarily gates
admission if the callback identity is not yet associated), then services a
bounded native notification inbox on the actual main loop. While such
reconciliation is pending, the existing nonauthoritative inventory and
reconciliation-pending failures apply; synchronous Create, Refresh and Open
do not block on an action waiting for the calling main thread. Actual main
may service the bounded native inbox inline during explicit Refresh or
context creation; no nested event pump. On macOS 15+, calling
`MidiContext.Refresh()` on the actual OS main thread also takes a fresh
observation of the Apple UMP manager cache. Off-main Refresh normally uses
the copied mirror; if the mirror is invalid, it requests one main-loop
recovery and reports HistoryLost until it can be retried. No caller action
or dispatcher is retained. After genuine observer history loss, a
trustworthy fresh baseline and explicit context Refresh are required.
Disposing the context and creating a new one (on main for metadata
recovery if needed) is also a fresh context baseline; the process anchor
remains resident. Neither operation can force an OS/provider to publish
metadata it has withheld. When a whole-list scan was unstable and its
prior history cannot be established, explicit Refresh abandons that
uncertain history (Invalidated) and attempts a new baseline (Recovered);
it does not have to wait for a notification which may never arrive.
On Linux and Windows process preparation is a no-op with respect to native
infrastructure; ordinary context creation needs no preparation. ABI/load
preflight may still fail. Use matching native/managed versions; independent
native images/versions in one process are not guaranteed to cooperate.

Future Heresy integration must verify its actual initialization order, including
dependencies, and explicitly prepare before independent CoreMIDI access.

## Consumer example

    using DQD.MIDI;
    // At application startup: on macOS affirm first/exclusive CoreMIDI use.
    var preparation = MidiContext.TryInitializeProcess(dispatchToMainThread: PostToHostMain);
    if (!preparation.IsInitialized)
    {
        // Optional feature: inspect preparation.Error?.Diagnostic.
        return;
    }
    var result = MidiContext.TryCreate();
    if (result.Context is not { } midi)
    {
        // Optional feature: inspect result.Error?.Diagnostic.
        return;
    }
    using (midi)
    {
        var inventory = midi.GetInventory();
        if (!inventory.IsAuthoritative) return;
        // Present inventory.Endpoints and select an actual observed input.
        MidiEndpoint? selected = SelectInput(inventory.Endpoints);
        if (selected is null) return;
        using var input = midi.OpenInput(selected, group: 0);
        while (!stop.IsCancellationRequested)
        {
            ulong observed = midi.ActivityVersion;
            while (midi.TryReadChange() is { } change) ApplyTopology(change);
            while (input.TryRead() is { } received) Consume(received);
            if (input.Terminal is { } terminal)
            {
                ReleaseOwnedNotes(input.Generation, terminal);
                break;
            }
            midi.WaitForActivity(observed, stop); // transport consumer thread
        }
    }

Here `PostToHostMain(Action)` is supplied by the host, not by DQD.MIDI:
use the host's actual main-thread dispatcher, not an arbitrary managed
synchronization context. In a headless macOS application, start on the
native main thread, enqueue actions to a thread-safe queue, and service
the queue and CoreFoundation native main loop there; run the consumer
above on a separate thread. See the executable test host in
[tests/macos/Program.cs](../tests/macos/Program.cs). The library owns
neither the host loop nor a permanent managed callback.

For an explicitly selected output, use midi.OpenOutput(selectedOutput)
and output.Send(new MidiMessage(0xc0, 42)) to send exactly C0 2A in group 0.
Success is native acceptance only. No synthetic traffic occurs on open,
close, loss or receive. All seven channel voice statuses 80–EF allowed;
C/D families require two bytes, others three. Data is 7-bit. Channel is
the zero-based low nibble. Exact bytes retain Note On velocity zero, Note Off
release velocity, pitch bend's LSB/MSB and duplicates. Neither MIDI 2.0,
SysEx, scheduling nor a raw byte-stream parser is public.

## Observations and group selection

Each immutable descriptor has a direction, display name and disambiguation
detail. Names/details are labels, not routing keys; duplicate names legitimate.
SamePresenceAs compares context-scoped presence across metadata updates.
Selection additionally contains an opaque native group incarnation. Retain
the actual chosen descriptor, never reconstruct from labels/group. Different
contexts never share a token. Group addressability (native encoding ability)
and confirmed supported/unsupported masks are separate. Bits absent from
both support masks are unknown. A known empty set has all 16 unsupported
bits; it is not unknown. On macOS the native endpoint list controls
addressability and presence; the UMP manager supplies additional group
knowledge only. Cache-only removal or changed masks fence the affected
groups, not unrelated routes; absent or stale association is Unknown.
Provider state changes that are neither reported nor reflected in readable
metadata cannot be detected. The app can request Refresh on actual main,
then select/open afresh; a successful native send/open does not prove
physical delivery or current function-block support. Addressable
unknown group may be attempted without implying support; open success does not revise capability knowledge.
Group zero is default, not fallback; if unavailable, reject. Out-of-range
group, foreign descriptor, wrong direction and invalid message are argument
errors (invalid default message rejected on Send). A known unsupported or
unaddressable observation produces Unsupported; a once-selectable observation
whose native epoch is gone produces Stale or HistoryLost. Native operational
failures use MidiTransportException with Failure and operation-scoped
Diagnostic. Wrong-direction connection method is InvalidOperationException.
Cancellation is OperationCanceledException. Terminal send is not accepted;
examine its stable Terminal to distinguish route loss from explicit close.

Endpoint loss permanently retires presence and all group selections.
Trustworthy group loss/ambiguity alone changes only affected selection epoch
if continuity of other groups is known. Unknown-to-confirmed support
and ordinary metadata updates preserve selectable epochs. If continuity
cannot be established, retire the entire endpoint instead. Reappearance or
group restoration requires a fresh snapshot/observation and explicit open.
Successful connections have independent monotonic generations within context.
No pairing or implicit reopen.

GetInventory is an atomic native snapshot at captured revision; it can
naturally be superseded immediately. TryReadChange destructively consumes
the one ordered context change stream, started at successful initial
reconciliation. Records at or before a captured snapshot revision are
historical observations, not instructions to regress that snapshot. Applying
only newer records to that snapshot is valid for current state, but
applications needing history should still observe older records. Upsert
carries full descriptor, Removed carries retired descriptor; Recovered means
take a fresh snapshot. Refresh does not drain/reset history. In particular
remove/readd at same native key creates two ordered records even if Refresh
sees only replacement. Enumeration reorder isn't loss. Initialization does
not return until subscribe-before-snapshot reconciliation establishes an
authoritative inventory (possibly empty). On macOS a hard property
query failure for an enumerated individual ref excludes that ref from
the observed eligible inventory, even if the endpoint disappears between
enumeration and lookup. Other independently validated entries remain
authoritative; the optional MidiInventory.Diagnostic reports a nonfatal
omission in such a snapshot. Already-observed matching selections are
retired, with the native diagnostic on affected routes; a subsequently
usable exact ref gets a fresh selection. A changed parent or definite
observed disappearance without a matching notice similarly retires the
exact observation. A wholly unstable enumeration, ambiguous setup-only
history without concrete differences, observer overflow and unassociated
history corruption still fail closed. No attempt is made to preserve
continuity that the provider did not actually disclose.

On history loss all affected routes and observations are fenced at ingress.
The reference ABI invalidates the entire context conservatively. Inventory
becomes nonauthoritative and empty; MidiInventory.Diagnostic can describe the
observer/history failure even without a connection. Invalidated is out of band, with reason
and revision, even if change ring is full. Missing revision interval is
explicitly lost, not fabricated changes. Refresh attempts trustworthy
reconciliation with new tokens; failed observer cannot become an empty
available inventory. Terminal reasons distinguish route failure, group or
endpoint loss, overload, history loss, backend failure, close and disposal.

## Pull, ordering and terminal boundaries

No managed data/control queue, background worker, dispatch callback or implicit
prefetch. Native queues bounded; ABI returns one complete record at a time.
Operations within a context serialized at managed gate. Destructive topology
stream and each input stream have single logical consumer semantics; multiple
readers divide records, not broadcast. WaitForActivity doesn't hold gate while
sleeping. Sample ActivityVersion before draining then wait with that version
to avoid lost wakeup. Spurious wakeups permitted; cancellation wakes native
wait through library-only cancellation registration. Wake is context-wide:
topology, data, terminal and open completion. 64 concurrent native waits per
context allowed; excess fails explicitly. API is blocking/pull-based:
consumers can designate their own non-realtime worker. Never block Heresy's
audio callback to wait/open.

Native receive ingress assigns per-generation sequence atomically with
enqueue, preserving batch order and original Stopwatch ticks. Equal ticks
and repeated values not sorted/deduplicated. No physical cross-device order
inferred. Native receive filters other groups and valid unsupported frames.
Malformed/truncated channel frames or receive failures undermining fidelity
terminate affected route; ABI backend validates complete values before
enqueue. Defensive managed ABI checks reject invalid records rather than
alter bytes. Raw framing backends must handle running status/interspersed
realtime without loss of framing.

Native read atomically checks generation activity and dequeues under
ingress guard: delivery linearization point. No intermediate managed
queue permits prefetched data to bypass later native loss. Loss before that
point prevents delivery; delivery already linearized when loss overlaps is
in flight and may return after native retirement. Returned immutable value
stays a description of old generation. Managed gate ensures no later read
linearizes after managed close; it cannot control when caller processes
previously delivered value or schedules continuation. Terminal discards
native data. Terminals are not ordinary queue records: first cause wins
under native guard and is stored independent of data/control space.
Managed connection retains one immutable terminal result, including output;
lookup repeatable (not repeated transition). Closing terminal is idempotent.
Query Terminal after close/disposal even if consumer never drained anything.
Operations observing terminal, new open reservations and context disposal
reclaim managed live registry entry and native generation slot. Holder
keeps its terminal, not a log. Stopped consumer cannot prevent disposal;
active/terminal registry entries bounded by native reservations.

Reservation checks exact presence/group epoch and reserves generation before
backend registration. Provisional capture excluded even if registered.
Open waits for actual native completion and publishes under ingress guard
only after rechecking selection, cancellation (managed before the call)
and context state. Data ingested after native publication eligible immediately,
even before Open returns. Cancellation overlapping successful publication
is in flight: publication wins; caller owns connection. Cancellation seen
before publish cancels reservation. On pending cancellation/loss, cancel and
release detach managed ownership; backend retains bounded late-completion
state until reclaimable, without published connection or terminal event.
Context shutdown wakes pending operations, fences publication and drains/joins
native infrastructure during destroy. No guarantee OS async operation
immediately cancelable. Capacity may fail while late operations outstanding.

Send validates value managed and native. Known ingress loss rejects send
independently of managed observation; no lookup/fallback. Native send
linearizes at acceptance on exact opened route; overlapping close/loss after
acceptance cannot undo it. Backend whose send API cannot share guard must pin
exact port and reserve operation while checking generation, preserving
documented in-flight boundary. No redirect. Failure reported even if outcome
uncertain; no retry. Route-specific failure not observer failure.

Close atomically fences capture/send/delivery and retires logical ownership;
physical teardown can defer until pinned calls/callbacks release references.
Shutdown sets context-disposed cause only on nonterminal routes, wakes waiters
and prevents publication. Managed disposal stores published terminals before
releasing context, waits only for library wait calls/cancellation registrations
(not consumer work), and destroys outside managed gate. Concurrent disposers
join cleanup. SafeHandle finalizer fallback only; deterministic Dispose
required. Do not assume native close implies callback quiescence.

## Limit of identity safety

Observed-incarnation safety, not absolute physical identity. WinRT native ID
and ALSA address reuse can allow stale NEW selection to reach replacement
before loss observed. CoreMIDI same-ref reuse not demonstrated but cannot be
excluded even for existing ref-addressed sends. Accepted pre-observation OS
gaps not permission to route after ingress retirement. Stronger native route
ownership (existing ALSA subscription or opened WinRT object) must be
preserved. See feasibility evidence in repository.
