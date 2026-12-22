using System.Collections.Immutable;

namespace DQD.MIDI;

public enum MidiDirection { Input, Output }
public enum GroupSupport { Unknown, Unsupported, Supported }
public enum TerminalReason { Closed = 1, EndpointLost, GroupLost, RouteFailure, HistoryLost, Overload, ContextDisposed, BackendFailure }
public enum TopologyChangeKind { Upsert = 1, Removed, Invalidated, Recovered }
public enum MidiFailure { Unavailable, Incompatible, Stale, Unsupported, NativeFailure, Capacity, Closed, HistoryLost, ProcessInitializationRequired, MainThreadDispatcherRequired, MainThreadDispatchFailed, ProcessInitializationInProgress }

public sealed record MidiDiagnostic(string Operation, uint NativeDomain, long NativeCode, string Message);
public sealed class MidiTransportException(MidiFailure failure, MidiDiagnostic diagnostic) : Exception(diagnostic.Message)
{
    public MidiFailure Failure { get; } = failure;
    public MidiDiagnostic Diagnostic { get; } = diagnostic;
}
public sealed record MidiAvailability(MidiContext? Context, MidiTransportException? Error)
{
    public bool IsAvailable => Context is not null;
}
/// <summary>Process preparation result, with no caller-owned lease or context.</summary>
public sealed record MidiProcessInitialization(MidiTransportException? Error)
{
    public bool IsInitialized => Error is null;
}
public sealed record MidiTerminal(TerminalReason Reason, MidiDiagnostic? Diagnostic);
public sealed record MidiInventory(ulong Revision, bool IsAuthoritative, ImmutableArray<MidiEndpoint> Endpoints)
{
    /// <summary>Observation failure when nonauthoritative; may also report a nonfatal
    /// individual endpoint omission in an otherwise authoritative inventory.</summary>
    public MidiDiagnostic? Diagnostic { get; init; }
}
public sealed record MidiTopologyChange(ulong Revision, TopologyChangeKind Kind, MidiEndpoint? Endpoint, TerminalReason? Reason);
public readonly record struct MidiReception(MidiEndpoint Endpoint, int Group, ulong Generation, ulong Sequence, long Timestamp, MidiMessage Message);

/// <summary>A context-scoped observation, not a persistent hardware identifier.</summary>
public sealed class MidiEndpoint
{
    internal object Owner { get; }
    internal ulong Presence { get; }
    internal ImmutableArray<ulong> Selections { get; }
    public MidiDirection Direction { get; }
    public string Name { get; }
    public string Detail { get; }
    public ushort AddressableGroups { get; }
    public ushort SupportedGroups { get; }
    public ushort UnsupportedGroups { get; }
    internal MidiEndpoint(object owner, ulong presence, MidiDirection direction, string name, string detail,
        ushort addressable, ushort supported, ushort unsupported, ImmutableArray<ulong> selections)
    {
        Owner = owner; Presence = presence; Direction = direction; Name = name; Detail = detail;
        AddressableGroups = addressable; SupportedGroups = supported; UnsupportedGroups = unsupported; Selections = selections;
    }
    public bool SamePresenceAs(MidiEndpoint? other) =>
        other is not null && ReferenceEquals(Owner, other.Owner) && Presence == other.Presence;
    public GroupSupport GetGroupSupport(int group)
    {
        if ((uint)group > 15) throw new ArgumentOutOfRangeException(nameof(group));
        int mask = 1 << group;
        return (SupportedGroups & mask) != 0 ? GroupSupport.Supported :
            (UnsupportedGroups & mask) != 0 ? GroupSupport.Unsupported : GroupSupport.Unknown;
    }
}
