using System.Runtime.InteropServices;
using System.Text;
using DQD.MIDI;

internal static unsafe class Fixture
{
    private const string Lib = "DQD.MIDI.Native";
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] internal static extern void dm_test_mode(uint mode);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] internal static extern uint dm_test_contexts();
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern int dm_test_upsert(nint c, ulong key, uint dir, uint addr, uint yes, uint no, byte* name, uint len);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern int dm_test_capture(nint c, ulong gen, uint group, long ticks, byte* bytes, uint len);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern void dm_test_remove(nint c, ulong key, uint dir);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern void dm_test_invalidate(nint c, int observer);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern void dm_test_flags(nint c, uint flags);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern ulong dm_test_pending(nint c);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern uint dm_test_slots(nint c);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern ulong dm_test_sent(nint c, ulong* gen,uint* group,uint* length,byte* bytes);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] internal static extern uint dm_test_retained();
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern uint dm_test_waiters(nint c);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern uint dm_test_send_waiting(nint c);
    [DllImport(Lib, CallingConvention=CallingConvention.Cdecl)] private static extern void dm_test_group_ambiguity(nint c,ulong key,uint dir,uint group);
    internal static uint Waiters(MidiContext c)=>dm_test_waiters(c.TestPointer);
    internal static bool SendWaiting(MidiContext c)=>dm_test_send_waiting(c.TestPointer)!=0;
    internal static void Ambiguity(MidiContext c,ulong key,MidiDirection dir,uint group)=>dm_test_group_ambiguity(c.TestPointer,key,(uint)dir,group);
    internal static void Upsert(MidiContext c, ulong key, MidiDirection dir, string name, uint addr=1,uint yes=1,uint no=65534) =>
        Upsert(c,key,dir,Encoding.UTF8.GetBytes(name),addr,yes,no);
    internal static void Upsert(MidiContext c,ulong key,MidiDirection dir,byte[] name,uint addr=1,uint yes=1,uint no=65534)
    { fixed(byte* p=name) if(dm_test_upsert(c.TestPointer,key,(uint)dir,addr,yes,no,p,(uint)name.Length)!=1)throw new Exception("fixture insert"); }
    internal static bool Capture(MidiContext c,ulong gen,int group,long ticks,params byte[] message)
    { fixed(byte* p=message) return dm_test_capture(c.TestPointer,gen,(uint)group,ticks,p,(uint)message.Length)==1; }
    internal static void Remove(MidiContext c,ulong key,MidiDirection dir) => dm_test_remove(c.TestPointer,key,(uint)dir);
    internal static void Invalidate(MidiContext c,bool observer=false) => dm_test_invalidate(c.TestPointer,observer?1:0);
    internal static void Flags(MidiContext c,uint flags) => dm_test_flags(c.TestPointer,flags);
    internal static ulong Pending(MidiContext c) => dm_test_pending(c.TestPointer);
    internal static uint Slots(MidiContext c) => dm_test_slots(c.TestPointer);
    internal static (ulong Count,ulong Generation,uint Group,byte[] Bytes) Sent(MidiContext c)
    {
        ulong gen;uint group,len;byte* p=stackalloc byte[3];
        ulong count=dm_test_sent(c.TestPointer,&gen,&group,&len,p);
        return (count,gen,group,new ReadOnlySpan<byte>(p,(int)len).ToArray());
    }
}
