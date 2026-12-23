using System.Collections.Immutable;
using System.Diagnostics;

namespace DQD.MIDI;

/// <summary>Independent, pull-based MIDI transport. No user code is called by the transport.</summary>
public sealed unsafe class MidiContext : IDisposable
{
    private readonly object gate = new(), identity = new();
    private readonly Native.Api api;
    private readonly Native.ContextHandle handle;
    private readonly Dictionary<ulong, MidiConnection> connections = new();
    private bool disposing, disposed;
    private int waiters;
    private nint Pointer => handle.DangerousGetHandle();
    private MidiContext(Native.Api api, nint pointer) { this.api = api; handle = new(pointer, api); }
    internal nint TestPointer => Pointer;

    /// <summary>Prepare MIDI process infrastructure. Required before TryCreate on macOS;
    /// no-op with respect to native infrastructure on Windows and Linux.</summary>
    /// <param name="dispatchToMainThread">When required by the native runtime,
    /// a service that posts the supplied action exactly once to the actual OS
    /// main thread and returns promptly. Not used on Windows/Linux or after
    /// successful process preparation. On a verified main thread preparation
    /// runs inline; no post is necessary. The service is not retained.</param>
    /// <remarks>On macOS the caller affirms that DQD.MIDI is the first and exclusive
    /// CoreMIDI integration in the process for its lifetime. On runtimes with
    /// main-thread metadata APIs the actual native main loop must also continue
    /// to be serviced. A successful dispatch does not verify future loop service.
    /// Off-main calls may wait up to ten seconds after posting; concurrent
    /// preparation returns ProcessInitializationInProgress, not a blocking wait.
    /// Failure after anchor activation is fail-closed; restart the process.
    /// The native anchor persists until process exit; there is no disposal or lease.
    /// Independent duplicate native images or versions need not cooperate.</remarks>
    public static MidiProcessInitialization TryInitializeProcess(Action<Action>? dispatchToMainThread = null) =>
        InitializeProcess(false, dispatchToMainThread);
    internal static MidiProcessInitialization InitializeProcessForTest(Action<Action>? dispatchToMainThread = null) =>
        InitializeProcess(true, dispatchToMainThread);

    // A posted action owns only one small transaction, not the supplied
    // dispatcher, caller's context, or a borrowed pointer. Native code is
    // pinned before a request is posted. Late/duplicate actions are inert.
    private sealed class PreparationWork(Native.Api api, ulong token)
    {
        private int claimed;
        internal readonly TaskCompletionSource<MidiTransportException?> Completion =
            new(TaskCreationOptions.RunContinuationsAsynchronously);
        internal void Abandon() => Interlocked.Exchange(ref claimed, 1);
        internal void Execute()
        {
            if (Interlocked.Exchange(ref claimed, 1) != 0) return;
            try
            {
                var error = Prepare(api, Native.PrepStage.Main, token);
                Completion.TrySetResult(error);
            }
            catch (Exception e)
            {
                Completion.TrySetResult(DispatchFailure("execute main-thread preparation", e.Message));
            }
        }
    }

    private static MidiTransportException DispatchFailure(string operation, string message) =>
        new(MidiFailure.MainThreadDispatchFailed, new(operation, 0, 0, message));

    private static MidiTransportException? Prepare(Native.Api api, Native.PrepStage stage, ulong token)
    {
        Native.Error error = default;
        var status = api.InitializeProcess((uint)stage, &token, &error);
        return status == Native.Status.Ok ? null : Native.Failure("initialize process: " + stage, status, error);
    }

    private static MidiProcessInitialization InitializeProcess(bool allowTest, Action<Action>? dispatchToMainThread)
    {
        try
        {
            var api = Negotiate(allowTest);
            Native.Error error = default; ulong token = 0;
            var stage = dispatchToMainThread is null ? Native.PrepStage.Begin : Native.PrepStage.BeginDispatch;
            var status = api.InitializeProcess((uint)stage, &token, &error);
            if (status == Native.Status.Ok) return new(null);
            if (status != Native.Status.PrepareMainPending)
                return new(Native.Failure("initialize process", status, error));
            // Native transaction is exclusively owned by this invocation. The
            // worker's private anchor has completed; it never waits on this work.
            PreparationWork? work = null;
            bool committed = false;
            try
            {
                work = new PreparationWork(api, token);
                if (dispatchToMainThread is null)
                    return new(DispatchFailure("initialize process", "Native backend requested an unavailable dispatcher."));
                if (Prepare(api, Native.PrepStage.IsMain, token) is null)
                    work.Execute();
                else
                {
                    try { dispatchToMainThread(work.Execute); }
                    catch (Exception e) { return new(DispatchFailure("post main-thread preparation", e.Message)); }
                }
                if (!work.Completion.Task.Wait(TimeSpan.FromSeconds(10)))
                    return new(DispatchFailure("execute main-thread preparation", "Main-thread action did not complete within ten seconds."));
                if (work.Completion.Task.Result is {} mainError) return new(mainError);
                var commitError = Prepare(api, Native.PrepStage.Commit, token);
                committed = commitError is null;
                return new(commitError);
            }
            finally
            {
                work?.Abandon();
                if (!committed) _ = Prepare(api, Native.PrepStage.Abandon, token);
            }
        }
        catch (MidiTransportException e) { return new(e); }
        catch (Exception e) when (IsLoadFailure(e)) { return new(LoadFailure(e)); }
    }

    private static bool IsLoadFailure(Exception e) =>
        e is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException or PlatformNotSupportedException;
    private static MidiTransportException LoadFailure(Exception e) =>
        new(MidiFailure.Unavailable, new("load native backend", 0, e.HResult, e.Message));

    private static Native.Api Negotiate(bool allowTest)
    {
        Native.Api api = default;
        var status = Native.GetApi(Native.Version, (uint)sizeof(Native.Api), &api);
        if (status != Native.Status.Ok || api.Version != Native.Version || api.Size != sizeof(Native.Api) ||
            !api.Complete || api.Reserved != 0 || (api.Flags & ~1u) != 0)
            throw Native.Failure("ABI negotiation", Native.Status.Incompatible);
        if ((api.Flags & 1) != 0 && !allowTest)
            throw new MidiTransportException(MidiFailure.Unavailable, new("initialization", 0, 0, "Test-only backend."));
        if (api.Frequency() != Stopwatch.Frequency) throw Native.Failure("clock frequency", Native.Status.Incompatible);
        for (int i = 0; i < 8; i++)
        {
            long before = Stopwatch.GetTimestamp(), sample = api.Timestamp(), after = Stopwatch.GetTimestamp();
            if (sample < before || sample > after) throw Native.Failure("clock domain", Native.Status.Incompatible);
        }
        return api;
    }

    /// <summary>Create an independent context with reconciled native history.
    /// On macOS returns ProcessInitializationRequired before explicit successful
    /// process preparation; never implicitly activates CoreMIDI.</summary>
    public static MidiAvailability TryCreate() => Create(false);
    internal static MidiAvailability CreateForTest() => Create(true);
    private static MidiAvailability Create(bool allowTest)
    {
        Native.Api api = default;
        MidiContext? context = null;
        try
        {
            api = Negotiate(allowTest);
            Native.Error error = default;
            nint pointer = 0;
            var status = api.Create(&pointer, &error);
            if (status != Native.Status.Ok) throw Native.Failure("initialize", status, error);
            if (pointer == 0) throw Native.Failure("initialize", Native.Status.Failed);
            try { context = new(api, pointer); }
            catch { api.Destroy(pointer); throw; }
            var initial = context.GetInventory();
            if (!initial.IsAuthoritative)
                throw new MidiTransportException(MidiFailure.HistoryLost,
                    initial.Diagnostic ?? new("initial reconciliation", 0, 0, "Observation history lost."));
            return new(context, null);
        }
        catch (MidiTransportException e) { context?.Dispose(); return new(null, e); }
        catch (Exception e) when (IsLoadFailure(e))
        {
            context?.Dispose();
            return new(null, LoadFailure(e));
        }
        catch { context?.Dispose(); throw; }
    }

    private void CheckOpen()
    {
        if (disposing) throw Native.Failure("context", Native.Status.Closed);
    }

    public MidiInventory GetInventory()
    {
        lock (gate)
        {
            CheckOpen();
            using var lease = handle.Acquire();
            Native.Endpoint[] entries = new Native.Endpoint[Native.MaxEndpoints];
            Native.Snapshot snapshot = default; Native.Error error = default;
            fixed (Native.Endpoint* p = entries)
            {
                var status = api.GetSnapshot(Pointer, &snapshot, p, Native.MaxEndpoints, &error);
                if (status != Native.Status.Ok) throw Native.Failure("snapshot", status, error);
            }
            if (snapshot.Count > entries.Length || (snapshot.Valid == 0 && snapshot.Count != 0))
                throw new InvalidOperationException("Invalid ABI snapshot.");
            var result = ImmutableArray.CreateBuilder<MidiEndpoint>((int)snapshot.Count);
            for (int i = 0; i < snapshot.Count; i++) result.Add(Native.Convert(identity, entries[i]));
            return new(snapshot.Revision, snapshot.Valid != 0, result.MoveToImmutable())
            {
                Diagnostic = error.Domain != 0
                    ? Native.Diagnostic("observer", error, snapshot.Valid == 0 ? "Observation history lost." : "Inventory observation warning.") : null
            };
        }
    }

    /// <summary>Reconcile the native inventory and recover a lost observation baseline.
    /// On macOS, call on the actual OS main thread for a fresh read of the UMP
    /// manager cache as well. This cannot force the provider to update its cache.
    /// An off-main call never waits for main; if the mirror is invalid it requests
    /// main-loop recovery and reports HistoryLost until the caller can retry.</summary>
    public void Refresh()
    {
        lock (gate)
        {
            CheckOpen(); using var lease = handle.Acquire(); Native.Error error = default;
            var status = api.Refresh(Pointer, &error);
            if (status != Native.Status.Ok) throw Native.Failure("refresh", status, error);
        }
    }

    public MidiTopologyChange? TryReadChange()
    {
        lock (gate)
        {
            CheckOpen(); using var lease = handle.Acquire(); Native.Change change = default;
            var status = api.GetChange(Pointer, &change);
            if (status == Native.Status.Empty) return null;
            if (status != Native.Status.Ok) throw Native.Failure("topology read", status);
            return new(change.Revision, (TopologyChangeKind)change.Kind,
                change.Kind is 1 or 2 ? Native.Convert(identity, change.Endpoint) : null,
                change.Reason == 0 ? null : (TerminalReason)change.Reason);
        }
    }

    public ulong ActivityVersion
    {
        get { lock (gate) { CheckOpen(); using var lease = handle.Acquire(); return api.Activity(Pointer); } }
    }

    /// <summary>Wait until activity differs from a previously sampled version. May wake spuriously.</summary>
    public void WaitForActivity(ulong observedVersion, CancellationToken cancellationToken = default)
    {
        nint pointer;
        lock (gate)
        {
            CheckOpen();
            if (waiters == Native.MaxConnections) throw Native.Failure("wait", Native.Status.Capacity);
            waiters++; pointer = Pointer;
        }
        try
        {
            // Disposal keeps the context alive until all these native calls and registrations leave.
            using var registration = cancellationToken.Register(() => Wake(pointer));
            cancellationToken.ThrowIfCancellationRequested();
            api.Wait(pointer, observedVersion);
            cancellationToken.ThrowIfCancellationRequested();
        }
        finally
        {
            lock (gate) { waiters--; Monitor.PulseAll(gate); }
        }
    }
    private void Wake(nint pointer) => api.Wake(pointer);

    public MidiConnection OpenInput(MidiEndpoint endpoint, int group = 0, CancellationToken cancellationToken = default) =>
        Open(endpoint, MidiDirection.Input, group, cancellationToken);
    public MidiConnection OpenOutput(MidiEndpoint endpoint, int group = 0, CancellationToken cancellationToken = default) =>
        Open(endpoint, MidiDirection.Output, group, cancellationToken);

    private MidiConnection Open(MidiEndpoint endpoint, MidiDirection direction, int group, CancellationToken token)
    {
        ArgumentNullException.ThrowIfNull(endpoint);
        if (!ReferenceEquals(endpoint.Owner, identity) || endpoint.Direction != direction)
            throw new ArgumentException("Endpoint is foreign or has the wrong direction.", nameof(endpoint));
        if ((uint)group > 15) throw new ArgumentOutOfRangeException(nameof(group));
        if (endpoint.Selections[group] == 0)
            throw Native.Failure("group selection", Native.Status.Unsupported);
        ulong generation = 0;
        bool published = false;
        try
        {
            lock (gate)
            {
                CheckOpen(); token.ThrowIfCancellationRequested();
                using var lease = handle.Acquire();
                // Reclaim terminal connections without making caller-held terminal results disappear.
                foreach (var existing in connections.Values.ToArray()) ObserveTerminal(existing);
                Native.Error error = default;
                var status = api.BeginOpen(Pointer, endpoint.Presence, endpoint.Selections[group],
                    (uint)direction, (uint)group, &generation, &error);
                if (status != Native.Status.Ok) throw Native.Failure("reserve open", status, error);
            }
            // Allocate managed ownership before publication. A successful native publish is the
            // sole publication boundary, even if a loss follows before Open returns.
            MidiConnection connection = new(this, endpoint, group, generation);
            while (true)
            {
                ulong observed;
                lock (gate)
                {
                    CheckOpen(); token.ThrowIfCancellationRequested();
                    using var lease = handle.Acquire();
                    observed = api.Activity(Pointer);
                    Native.Error error = default;
                    // Add before native publication (no other managed operation can see the entry).
                    connections.Add(generation, connection);
                    var status = api.Publish(Pointer, generation, &error);
                    if (status == Native.Status.Ok) { published = true; return connection; }
                    connections.Remove(generation);
                    if (status != Native.Status.Pending) throw Native.Failure("complete open", status, error);
                }
                WaitForActivity(observed, token);
            }
        }
        finally
        {
            if (!published && generation != 0)
                lock (gate) { if (!disposing) { using var lease = handle.Acquire(); api.Cancel(Pointer, generation); api.Release(Pointer, generation); } }
        }
    }

    private MidiTerminal? ObserveTerminal(MidiConnection connection)
    {
        if (connection.CachedTerminal is not null) return connection.CachedTerminal;
        using var lease = handle.Acquire();
        Native.Terminal terminal = default;
        var status = api.GetTerminal(Pointer, connection.Generation, &terminal);
        if (status == Native.Status.Ok) StoreTerminal(connection, terminal);
        else if (status != Native.Status.Empty) throw Native.Failure("terminal", status);
        return connection.CachedTerminal;
    }
    private void StoreTerminal(MidiConnection connection, Native.Terminal terminal)
    {
        connection.CachedTerminal = Native.Convert(terminal);
        connections.Remove(connection.Generation);
        api.Release(Pointer, connection.Generation);
    }
    internal MidiTerminal? GetTerminal(MidiConnection connection)
    {
        lock (gate) return connection.CachedTerminal ?? ObserveTerminal(connection);
    }
    internal void Close(MidiConnection connection)
    {
        lock (gate)
        {
            if (connection.CachedTerminal is not null) return;
            using var lease = handle.Acquire();
            Native.Terminal terminal = default;
            api.Close(Pointer, connection.Generation, &terminal);
            StoreTerminal(connection, terminal);
        }
    }
    internal MidiReception? Read(MidiConnection connection)
    {
        lock (gate)
        {
            if (connection.Direction != MidiDirection.Input) throw new InvalidOperationException("Not an input.");
            if (connection.CachedTerminal is not null) return null;
            using var lease = handle.Acquire();
            Native.Message record = default;
            var status = api.Read(Pointer, connection.Generation, &record);
            if (status == Native.Status.Terminal) { ObserveTerminal(connection); return null; }
            if (status == Native.Status.Empty) return null;
            if (status != Native.Status.Ok) throw Native.Failure("read", status);
            if (record.Generation != connection.Generation || record.Length is not (2 or 3))
            {
                Close(connection);
                throw new InvalidOperationException("Invalid ABI data record.");
            }
            MidiMessage message;
            try { message = MidiMessage.FromBytes(new ReadOnlySpan<byte>(record.Bytes, (int)record.Length)); }
            catch (ArgumentException) { Close(connection); throw; }
            return new(connection.Endpoint, connection.Group, record.Generation, record.Sequence, record.Ticks, message);
        }
    }
    internal void Send(MidiConnection connection, MidiMessage message)
    {
        if (!message.IsValid) throw new ArgumentException("Invalid message.", nameof(message));
        lock (gate)
        {
            if (connection.Direction != MidiDirection.Output) throw new InvalidOperationException("Not an output.");
            if (connection.CachedTerminal is not null) throw Native.Failure("send", Native.Status.Terminal);
            using var lease = handle.Acquire();
            byte* bytes = stackalloc byte[3];
            message.CopyTo(new Span<byte>(bytes, 3));
            Native.Error error = default;
            var status = api.Send(Pointer, connection.Generation, bytes, (uint)message.Length, &error);
            if (status != Native.Status.Ok)
            {
                ObserveTerminal(connection);
                throw Native.Failure("send", status, error);
            }
        }
    }

    public void Dispose()
    {
        lock (gate)
        {
            if (disposing)
            {
                while (!disposed) Monitor.Wait(gate);
                return;
            }
            disposing = true;
            api.Shutdown(Pointer);
            foreach (var connection in connections.Values.ToArray())
            {
                Native.Terminal terminal = default;
                api.Close(Pointer, connection.Generation, &terminal);
                StoreTerminal(connection, terminal);
            }
            while (waiters != 0) Monitor.Wait(gate);
        }
        try { handle.Dispose(); }
        finally { lock (gate) { disposed = true; Monitor.PulseAll(gate); } }
    }
}

public sealed class MidiConnection : IDisposable
{
    private readonly MidiContext context;
    internal MidiTerminal? CachedTerminal;
    internal MidiConnection(MidiContext context, MidiEndpoint endpoint, int group, ulong generation)
    { this.context = context; Endpoint = endpoint; Group = group; Generation = generation; }
    public MidiEndpoint Endpoint { get; }
    public MidiDirection Direction => Endpoint.Direction;
    public int Group { get; }
    public ulong Generation { get; }
    public MidiTerminal? Terminal => context.GetTerminal(this);
    public MidiReception? TryRead() => context.Read(this);
    public void Send(MidiMessage message) => context.Send(this, message);
    public void Dispose() => context.Close(this);
}
