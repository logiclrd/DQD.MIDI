using System.Collections.Concurrent;
using System.Runtime.InteropServices;

// Independent WinMM byte oracle, only in the desktop qualification app.
// Unique fixture name (optionally with numeric loopMIDI suffix) in each direction; no production fallback.
internal sealed class Peer : IDisposable
{
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    private struct InCaps
    {
        public ushort Manufacturer, Product;
        public uint DriverVersion;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string Name;
        public uint Support;
    }
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    private struct OutCaps
    {
        public ushort Manufacturer, Product;
        public uint DriverVersion;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string Name;
        public ushort Technology, Voices, Notes, ChannelMask;
        public uint Support;
    }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)]
    private delegate void Callback(nint handle,uint message,nuint instance,nuint param1,nuint param2);
    private const string Winmm="winmm.dll";
    [DllImport(Winmm)] private static extern uint midiInGetNumDevs();
    [DllImport(Winmm)] private static extern uint midiOutGetNumDevs();
    [DllImport(Winmm, ExactSpelling=true)] private static extern uint midiInGetDevCapsW(nuint id,out InCaps caps,uint size);
    [DllImport(Winmm, ExactSpelling=true)] private static extern uint midiOutGetDevCapsW(nuint id,out OutCaps caps,uint size);
    [DllImport(Winmm)] private static extern uint midiInOpen(out nint input,uint id,Callback callback,nuint instance,uint flags);
    [DllImport(Winmm)] private static extern uint midiInStart(nint input);
    [DllImport(Winmm)] private static extern uint midiInStop(nint input);
    [DllImport(Winmm)] private static extern uint midiInReset(nint input);
    [DllImport(Winmm)] private static extern uint midiInClose(nint input);
    [DllImport(Winmm)] private static extern uint midiOutOpen(out nint output,uint id,nuint callback,nuint instance,uint flags);
    [DllImport(Winmm)] private static extern uint midiOutShortMsg(nint output,uint packed);
    [DllImport(Winmm)] private static extern uint midiOutClose(nint output);
    private readonly ConcurrentQueue<uint> received=new();
    private readonly Callback? callback;
    private int inputError;
    private nint input,output;
    private static void Ok(uint result,string operation) {
        if(result!=0)throw new InvalidOperationException($"{operation}: MMRESULT={result}");
    }
    internal static bool IsFixtureName(string label,string name) {
        if(label==name)return true;
        if(!label.StartsWith(name+" [",StringComparison.Ordinal)||!label.EndsWith(']'))return false;
        var digits=label.AsSpan(name.Length+2,label.Length-name.Length-3);
        if(digits.IsEmpty)return false;
        foreach(char digit in digits)if(!char.IsAsciiDigit(digit))return false;
        return true;
    }
    private static List<uint> Matches(string name,bool read) {
        var matches=new List<uint>();
        uint n=read?midiInGetNumDevs():midiOutGetNumDevs();
        for(uint i=0;i<n;i++) {
            string found;
            if(read){Ok(midiInGetDevCapsW(i,out var c,(uint)Marshal.SizeOf<InCaps>()),"midiInGetDevCaps");found=c.Name;}
            else {Ok(midiOutGetDevCapsW(i,out var c,(uint)Marshal.SizeOf<OutCaps>()),"midiOutGetDevCaps");found=c.Name;}
            if(IsFixtureName(found,name))matches.Add(i);
        }
        return matches;
    }
    internal static int Count(string name,bool read)=>Matches(name,read).Count;
    private static uint Unique(string name,bool read) {
        var matches=Matches(name,read);
        if(matches.Count!=1)throw new InvalidOperationException($"WinMM {(read?"input":"output")} fixture '{name}': {matches.Count} unique-name candidates");
        return matches[0];
    }
    internal Peer(string name,bool read) {
        uint id=Unique(name,read);
        Console.WriteLine($"Independent WinMM {(read?"receiver":"sender")} fixture={name}; enumerated index={id}");
        if(read) {
            callback=(_,kind,_,value,_)=>{
                if(kind==0x3c3||kind==0x3cc)received.Enqueue((uint)value); // MIM_DATA/MIM_MOREDATA
                else if(kind==0x3c5)Interlocked.Increment(ref inputError);
            };
            Ok(midiInOpen(out input,id,callback,0,0x30000),"midiInOpen");
            try{Ok(midiInStart(input),"midiInStart");}catch{midiInClose(input);input=0;throw;}
        } else Ok(midiOutOpen(out output,id,0,0,0),"midiOutOpen");
    }
    internal void Send(params byte[] bytes) {
        uint value=0;
        for(int i=0;i<bytes.Length;i++)value|=(uint)bytes[i]<<(8*i);
        Ok(midiOutShortMsg(output,value),"midiOutShortMsg");
    }
    internal uint? Read() {
        if(Volatile.Read(ref inputError)!=0)throw new InvalidOperationException("WinMM peer reported MIM_ERROR");
        return received.TryDequeue(out uint value)?value:null;
    }
    public void Dispose() {
        try{
            if(input!=0) {
                uint stop=midiInStop(input),reset=midiInReset(input),close=midiInClose(input);
                input=0;Ok(stop,"midiInStop");Ok(reset,"midiInReset");Ok(close,"midiInClose");
            }
        }finally{
            if(output!=0){uint result=midiOutClose(output);output=0;Ok(result,"midiOutClose");}
            GC.KeepAlive(callback);
        }
    }
}
