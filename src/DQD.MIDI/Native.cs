using System.Collections.Immutable;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace DQD.MIDI;

internal static unsafe class Native
{
    internal const uint Version = 3;
    internal const int Text = 512, MaxEndpoints = 64, MaxConnections = 64;
    internal enum Status : int { Ok, Empty, Pending, Stale, Unsupported, Failed, Capacity, Terminal, Closed, Incompatible, History, InitializationRequired, DispatchRequired, DispatchFailed, InitializationInProgress, PrepareMainPending }
    internal enum PrepStage : uint { Begin, BeginDispatch, IsMain, Main, Commit, Abandon }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Error { internal long Code; internal uint Domain, Length; internal fixed byte Bytes[Text]; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Endpoint
    {
        internal ulong Presence;
        internal fixed ulong Selection[16];
        internal uint Direction, Addressable, Supported, Unsupported, NameLength, DetailLength;
        internal fixed byte Name[Text], Detail[Text];
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Change { internal ulong Revision; internal uint Kind, Reason; internal Endpoint Endpoint; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Message { internal ulong Generation, Sequence; internal long Ticks; internal uint Length; internal fixed byte Bytes[3]; internal byte Reserved; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Terminal { internal uint Reason, Operation; internal Error Error; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Snapshot { internal ulong Revision; internal uint Count, Valid; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Api
    {
        internal uint Version, Size, Flags, Reserved;
        internal delegate* unmanaged[Cdecl]<long> Frequency, Timestamp;
        internal delegate* unmanaged[Cdecl]<uint, ulong*, Error*, Status> InitializeProcess;
        internal delegate* unmanaged[Cdecl]<nint*, Error*, Status> Create;
        internal delegate* unmanaged[Cdecl]<nint, void> Shutdown, Destroy;
        internal delegate* unmanaged[Cdecl]<nint, ulong> Activity;
        internal delegate* unmanaged[Cdecl]<nint, void> Wake;
        internal delegate* unmanaged[Cdecl]<nint, ulong, void> Wait;
        internal delegate* unmanaged[Cdecl]<nint, Snapshot*, Endpoint*, uint, Error*, Status> GetSnapshot;
        internal delegate* unmanaged[Cdecl]<nint, Error*, Status> Refresh;
        internal delegate* unmanaged[Cdecl]<nint, Change*, Status> GetChange;
        internal delegate* unmanaged[Cdecl]<nint, ulong, ulong, uint, uint, ulong*, Error*, Status> BeginOpen;
        internal delegate* unmanaged[Cdecl]<nint, ulong, Error*, Status> Publish;
        internal delegate* unmanaged[Cdecl]<nint, ulong, void> Cancel;
        internal delegate* unmanaged[Cdecl]<nint, ulong, byte*, uint, Error*, Status> Send;
        internal delegate* unmanaged[Cdecl]<nint, ulong, Message*, Status> Read;
        internal delegate* unmanaged[Cdecl]<nint, ulong, Terminal*, Status> GetTerminal;
        internal delegate* unmanaged[Cdecl]<nint, ulong, Terminal*, void> Close;
        internal delegate* unmanaged[Cdecl]<nint, ulong, void> Release;
        internal bool Complete => Frequency != null && Timestamp != null && InitializeProcess != null && Create != null &&
            Shutdown != null && Destroy != null && Activity != null && Wake != null && Wait != null &&
            GetSnapshot != null && Refresh != null && GetChange != null && BeginOpen != null &&
            Publish != null && Cancel != null && Send != null && Read != null && GetTerminal != null &&
            Close != null && Release != null;
    }

    [DllImport("DQD.MIDI.Native", EntryPoint = "dqd_midi_get_api", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    internal static extern Status GetApi(uint version, uint size, Api* result);

    internal sealed class ContextHandle : SafeHandleZeroOrMinusOneIsInvalid
    {
        private readonly delegate* unmanaged[Cdecl]<nint, void> destroy;
        internal ContextHandle(nint value, Api api) : base(true) { destroy = api.Destroy; SetHandle(value); }
        internal Lease Acquire()
        {
            bool success = false;
            DangerousAddRef(ref success);
            return new(this);
        }
        internal readonly struct Lease(ContextHandle owner) : IDisposable
        {
            public void Dispose() => owner.DangerousRelease();
        }
        protected override bool ReleaseHandle() { destroy(handle); return true; }
    }
    // Invalid UTF-8 is replaced (never used as identity); embedded NUL is retained.
    internal static string Decode(byte* bytes, uint length) =>
        length <= Text ? Encoding.UTF8.GetString(new ReadOnlySpan<byte>(bytes, (int)length)) :
        throw new InvalidOperationException("Invalid ABI text length.");
    internal static MidiDiagnostic Diagnostic(string op, Error error, string fallback) =>
        new(op, error.Domain, error.Code, error.Length == 0 ? fallback : Decode(error.Bytes, error.Length));
    internal static MidiTransportException Failure(string op, Status status, Error error = default) =>
        new(status switch
        {
            Status.Stale => MidiFailure.Stale, Status.Unsupported => MidiFailure.Unsupported,
            Status.Capacity => MidiFailure.Capacity, Status.Closed or Status.Terminal => MidiFailure.Closed,
            Status.Incompatible => MidiFailure.Incompatible, Status.History => MidiFailure.HistoryLost,
            Status.InitializationRequired => MidiFailure.ProcessInitializationRequired,
            Status.DispatchRequired => MidiFailure.MainThreadDispatcherRequired,
            Status.DispatchFailed => MidiFailure.MainThreadDispatchFailed,
            Status.InitializationInProgress => MidiFailure.ProcessInitializationInProgress,
            _ => MidiFailure.NativeFailure
        }, Diagnostic(op, error, status.ToString()));
    internal static MidiEndpoint Convert(object owner, Endpoint e)
    {
        if (e.Presence == 0 || e.Direction > 1 || (e.Addressable | e.Supported | e.Unsupported) > 65535 ||
            (e.Supported & e.Unsupported) != 0) throw new InvalidOperationException("Invalid ABI endpoint.");
        var groups = ImmutableArray.CreateBuilder<ulong>(16);
        for (int i = 0; i < 16; i++)
        {
            bool selectable = (e.Addressable & ~e.Unsupported & (1u << i)) != 0;
            if (selectable != (e.Selection[i] != 0)) throw new InvalidOperationException("Invalid ABI selection.");
            groups.Add(e.Selection[i]);
        }
        return new(owner, e.Presence, (MidiDirection)e.Direction, Decode(e.Name, e.NameLength),
            Decode(e.Detail, e.DetailLength), (ushort)e.Addressable, (ushort)e.Supported, (ushort)e.Unsupported, groups.MoveToImmutable());
    }
    internal static MidiTerminal Convert(Terminal terminal) => new((TerminalReason)terminal.Reason,
        terminal.Error.Domain == 0 ? null : Diagnostic(terminal.Operation switch
        {
            1 => "receive", 2 => "send", 3 => "close", 4 => "observer", 5 => "backend",
            _ => "terminal"
        }, terminal.Error, "Native failure"));
}
