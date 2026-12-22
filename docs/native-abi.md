# Private DQD.MIDI ABI v3 (B3)

Canonical header: [dqd_midi.h](../native/include/dqd_midi.h).
Matched private releases, not third-party plugin ABI. One logical name;
sole production C linkage/cdecl export dqd_midi_get_api(version, size, table).
Reject incompatible version/size before ordinary calls. All ordinary entries
function pointers in negotiated table; missing pointer incompatible. Managed
checks flag bits and table size/version before ordinary calls, rejects test-only
flag in public initialization. Loader failures (missing asset/dependency/export,
incompatible image or unavailable platform) are optional feature failures,
not empty inventory. Loader diagnostic retained; .NET may not distinguish
precise missing dependency.

Natural alignment, no compiler-dependent enum/bool fields or platform
structs. Signed 64-bit ticks/codes, unsigned fixed-width counts, tokens,
masks and flags; pointer size 8 on all six target RIDs. C-compatible layout:
table 176, endpoint 1184, change 1200, message 32, error 528, terminal 536,
snapshot 16 bytes. For nonauthoritative snapshot, the existing caller-owned
error out-buffer carries the observation failure even when status is OK.
Native static assertions and managed sizeof tests.
Caller-owned buffers, no borrowed receive memory or cross-allocator frees.
Strings UTF-8 byte arrays with explicit length (0 empty, no null terminator
required, embedded NUL preserved, maximum 512 bytes). Invalid UTF-8 decoded
with replacement, never identity. If labels need shortening, do so at scalar
boundary. No null string pointer across ordinary calls. Diagnostic per call,
caller-initialized zero; status plus domain/code/message retains native error;
terminal may carry separate diagnostic plus operation (receive/send/close/observer/backend). Domains 1 ABI, 2 errno, 3 fixture, 4 HRESULT, 5 OSStatus,
6 Win32, 7 ALSA result. No process-global last
error. No exception may traverse C boundary: native backend catches OS/C++
failures and translates; shim uses bounded noexcept operations, catches
allocation exceptions in create.

## Ownership and implementation requirements

- ABI v3 replaces initialize_process(error) with initialize_process(stage, token*, error). No logical
  handle is returned. macOS establishes one process-resident anchor only on
  explicit successful preparation; create before completion returns
  DM_INITIALIZATION_REQUIRED without activating CoreMIDI. Native state is
  authoritative across managed load contexts using the same native image.
  Independent duplicate native images/versions need not cooperate.
  Windows/Linux preparation performs no infrastructure activation, and create
  does not require it. ABI v1/v2 are deliberately rejected, not reinterpreted.
  Begin with/without a dispatcher capability flag; macOS 15+ rejects
  missing capability without activation, starts the owner, then returns
  PREPARE_MAIN_PENDING and a transaction token. IS_MAIN verifies native
  thread identity, MAIN runs the actual manager setup, COMMIT enables
  readiness only after success and ABANDON permanently fails an attempted
  main phase. Tokens and phase checks exclude late/duplicate work.
  In-progress Begin fails immediately. No reverse managed callback or
  managed object crosses the ABI. Older macOS does not require the main
  phase; Linux/Windows accept Begin as infrastructure no-op.
- create returns reconciled context (subscription before snapshot) or no
  handle on failure; reclaim partially initialized resources first.
  snapshot copies current observation/revision atomically to caller storage.
  64 endpoints, 64 simultaneous/pending/retired-but-not-reclaimed route slots,
  64 waits per context are initial limits. Capacity exhaustion explicit;
  inventory overflow cannot silently truncate/publish inaccurate state.
  Revise private limits in tandem with managed declarations if needed before
  release. Shim capture capacity 64 per input and topology 32 records
  (backend may tune). No managed buffer, hence no separate managed overflow
  or prefetched managed delivery boundary.
- presence is context-unique observed nonzero 64-bit ID, not OS address.
  selection[g] is currently selectable group incarnation, nonzero only when
  backend-addressable and not confirmed unsupported. Every new incarnation
  fresh ID, no reuse; counters must fail closed on exhaustion rather than
  wrap. Direction 0 input/1 output. Detect lifecycle/ambiguity before
  changing authoritative inventory, retire selections and terminalize routes
  under ingress guard before signaling consumers. Named OS key never used
  as managed routing identifier. Retain exact stored native route internally.
  Snapshot after history gap cannot prove continuity.
- begin_open reserves, guards direction/group/selection and creates generation
  before capture registration. Returns OK/nonzero generation or failure/zero.
  publish returns PENDING until completion, OK only when published, or failure
  (reservation canceled/released). Completion before publication never
  produces public data/terminal. Check selection again at publish. Native
  completion signals activity regardless of consumer progress.
  Operations use generation, not pointer to native port/reusable slot.
- cancel marks unpublished reservation inactive; release drops consumer
  ownership, retaining bounded native reference/slot if completion pending.
  Late completion reclaims abandoned route rather than publishes. Close/retire
  and release distinct: no physical free in ingress guard; pin callbacks/ops
  separately. Release idempotent on nonexistent generation; normally exactly
  once. No unbounded tombstones. Published terminal persists until release;
  managed caches first. Terminal lookup OK only for published terminal, EMPTY
  otherwise. Close returns same first cause; synchronous teardown faults on an intentional close contribute
  close diagnostic without rewriting an existing transition. Deferred
  reclamation must retain no application callback references. A later
  infrastructure failure which compromises future routes/history must
  invalidate the context rather than silently proceed; it cannot
  retroactively change an already delivered terminal.
- Shared history invalidation atomically clears observations, retires
  connections and records sticky out-of-ring Invalidated. Refresh must
  establish trustworthy observations then Recovered with new tokens.
  Observer failure surfaced at create or invalidation; cannot be swallowed.
  Data overload retires affected route unless history also lost. First cause
  wins. No blocking on managed/UI consumer, per-message native heap allocation,
  synchronous logging or managed callbacks on high-priority receive. Shim
  preallocated arrays/short native guard sections; qualify production
  high-priority contention and reclamation.
- Read OK with complete current generation, EMPTY or TERMINAL; checks activity
  and removes record in one native guarded operation. No prefetched batch or
  second managed queue. Send exact bytes, selected group captured in route,
  success native acceptance, TERMINAL known loss, FAILED native diagnostic.
  Guard new ops and completion; in-flight acceptance may overlap retirement,
  never redirect. Native terminal first cause; route failure not observer loss.
- activity samples monotonic change counter; wait(context, observed) blocks
  until changed/stopped, including cancellation by wake. wake increments
  counter; shutdown fences/wakes all. No native lock held while waiting.
  Managed gate protects context ownership/ordinary calls, not waits.
  Native shutdown fences synchronously but no callback-dependent teardown
  holding state lock. Destroy owns final reclamation including backend worker
  join and pending resources; also works as finalizer fallback. Native
  independently retains callback state while referenced; logical close
  not proof callback cessation.

## Stopwatch domain

Verified dotnet/runtime v10.0.0 source:
[Stopwatch.Windows.cs](https://github.com/dotnet/runtime/blob/v10.0.0/src/libraries/System.Private.CoreLib/src/System/Diagnostics/Stopwatch.Windows.cs)
uses QPC/QPF directly;
[Stopwatch.Unix.cs](https://github.com/dotnet/runtime/blob/v10.0.0/src/libraries/System.Private.CoreLib/src/System/Diagnostics/Stopwatch.Unix.cs)
frequency 1e9 and Sys.GetTimestamp;
[pal_time.c](https://github.com/dotnet/runtime/blob/v10.0.0/src/native/libs/System.Native/pal_time.c)
delegates to minipal_hires_ticks;
[minipal/time.c](https://github.com/dotnet/runtime/blob/v10.0.0/src/native/minipal/time.c)
uses clock_gettime_nsec_np(CLOCK_UPTIME_RAW) when available (macOS),
otherwise CLOCK_MONOTONIC with seconds scaled to nanoseconds (Linux).
No assumed offset or mach_absolute_time conversion. Shipped runtime builds
may differ; initialize checks frequency and eight native samples bracketed
by Stopwatch reads, fails mismatch. Suite brackets 1000 samples each runner.
Signed ticks unchanged, original timestamp at earliest feasible ingress,
sequence assignment independent of timestamps. Actual production ingress
and six-RID builds B1–B3/Q1 qualification.

## Native lifecycle walkthrough (not production qualification)

- ALSA: topology owner watches announce and reconciles initial subscription
  + snapshot. Separate input handles/FIFOs per connection avoid demonstrated
  queued local-port reuse. Dedicated own-initiated private NO_EXPORT ports
  without local SUBS flags. Immediate subscriber-directed output only, not
  numeric remote address. Known subscription loss retires route; zero subscriber
  acceptance not delivery. Topology ENOSPC history loss; isolated input FIFO
  loss private terminal. Interruptible poll and join before handle release.
  Remaining: actual independent FIFO order, send/receive teardown and ingress
  clock qualification, native interleavings.
- Windows: native classic WinRT direction-specific watchers, exact native ID
  and actual port object. Subscribe/reconcile before create; worker/apartment
  handles async open, stores result against generation, signals completion.
  Publish checks current selection; cancellation/retirement releases late
  candidate. Event revocation/pinned state prevent freed callback state.
  No WinMM ordinal or mandatory MIDI Services. B2 requalifies unpackaged
  native initialization, apartments, watchers and virtual I/O; managed P1
  projection not C++/WinRT evidence.
- macOS: once activated retain minimal process-resident CoreMIDI anchor and
  serviced private run loop until exit, no logical registrations/data ports,
  no polling solely to keep anchor alive. Pin native module while retained
  worker/callback executes (including collectible load-context unload
  constraints); leaked client alone insufficient. Each context distinct
  registrations, inventory/routing; release all logical state. Exact retained
  endpoint ref, protocol-1 UMP groups, no UID/name fallback. Observe offline,
  parent/eligibility/removal/group ambiguity at ingress. Per-generation
  input block owns capture state and ignores old inactive generation even
  if block invocation outlives close. Teardown outside callback guard.
  No native disposal quiescence assumption. The host must explicitly prepare
  the process before any independent same-process CoreMIDI use, and must
  use only DQD.MIDI for CoreMIDI thereafter. Prior external ownership is
  unsupported, not mechanically detectable; mixed-use tests are characterization.
  B3 qualifies supported library-first history, module pinning and idle overhead. Fail availability/history if trustworthy observation
  cannot be established, no UI pump/polling workaround. Anchor macOS-only;
  Linux/Windows may fully unwind.

Shim's bounded pending reservation, generation reuse guard, complete-message
queue, native invalidation and stop/wake model common boundaries; not
OS-specific route ownership, notification history, native worker or callback
reclamation.
