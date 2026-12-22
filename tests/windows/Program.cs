using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using DQD.MIDI;

internal static class Program
{
    private static int assertions;
    private static readonly TimeSpan Timeout=TimeSpan.FromSeconds(12);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode)] private static extern int GetCurrentPackageFullName(ref uint size,nint buffer);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode)] private static extern nint GetModuleHandle(string module);
    [DllImport("ole32.dll")] private static extern int CoGetApartmentType(out int type,out int qualifier);
    [DllImport("ole32.dll")] private static extern int CoInitializeEx(nint reserved,uint flags);
    [DllImport("ole32.dll")] private static extern void CoUninitialize();
    private static (int Hr,int Type,int Qualifier) Apartment() {
        int hr=CoGetApartmentType(out int type,out int qualifier);return (hr,type,qualifier);
    }
    private static void Check(bool value,string description) {
        Interlocked.Increment(ref assertions);
        if(!value)throw new Exception("Assertion failed: "+description);
    }
    private static void Until(Func<bool> condition,string description) {
        var watch=Stopwatch.StartNew();
        while(!condition()){
            if(watch.Elapsed>Timeout)throw new TimeoutException(description);
            Thread.Sleep(1);
        }
    }
    private static void Report(string test,string description)=>Console.WriteLine($"{test}: PASS ({description}); assertions={assertions}");
    private static T Throws<T>(Action action) where T:Exception {
        try{action();}catch(T ex){Check(true,"expected "+typeof(T).Name);return ex;}
        throw new Exception("Expected "+typeof(T).Name);
    }
    private static MidiContext Create() {
        var a=MidiContext.TryCreate();
        if(a.Context is {} c)return c;
        throw new Exception($"Production activation failed; {a.Error?.Failure}; operation={a.Error?.Diagnostic.Operation}; domain={a.Error?.Diagnostic.NativeDomain}; native=0x{unchecked((uint)(a.Error?.Diagnostic.NativeCode??0)):X8}; {a.Error?.Message}");
    }
    private static void Inventory(MidiContext c) {
        var i=c.GetInventory();Check(i.IsAuthoritative,"both watchers reconciled");Check(i.Diagnostic==null,"valid inventory");
        Console.WriteLine($"inventory revision={i.Revision}; endpoints={i.Endpoints.Length}; authoritative={i.IsAuthoritative}");
        foreach(var e in i.Endpoints) {
            Check(e.AddressableGroups==1&&e.SupportedGroups==1&&e.UnsupportedGroups==65534,"group 0 only");
            Console.WriteLine($"  {e.Direction}: {e.Name} [{e.Detail}]");
        }
    }
    private static void ApartmentSmoke(bool sta) {
        Exception? error=null;
        var worker=new Thread(()=>{
            bool initialized=false;
            try {
                var before=Apartment();
                Console.WriteLine($"caller initial: {before}; explicitly initialize STA={sta}");
                if(sta) {
                    int hr=CoInitializeEx(0,2);Console.WriteLine($"CoInitializeEx(STA)=0x{hr:X8}");
                    Check(hr>=0,"caller STA init");initialized=true;
                }
                var prior=Apartment();
                using(var c=Create()) {
                    var during=Apartment();Console.WriteLine($"caller during context: {during}");
                    if(sta)Check(during==prior,"caller STA unchanged");
                    Inventory(c);
                    using var second=Create();Inventory(second);
                    c.Refresh();Inventory(c);
                    var old=c.GetInventory();
                    c.Refresh();
                    var fresh=c.GetInventory();
                    if(old.Revision==fresh.Revision)
                        Check(old.Endpoints.All(e=>fresh.Endpoints.Any(f=>e.SamePresenceAs(f))),"unmodified refresh preserves presence");
                }
                var after=Apartment();Console.WriteLine($"caller after shutdown: {after}");
                if(sta)Check(prior==after,"caller STA survives native shutdown");
                using var recreated=Create();Inventory(recreated);
            }catch(Exception ex){error=ex;}
            finally{if(initialized)CoUninitialize();}
        });
        worker.IsBackground=true;
        if(sta)worker.SetApartmentState(ApartmentState.STA);
        worker.Start();
        Check(worker.Join(TimeSpan.FromSeconds(100)),"headless apartment test finished");
        if(error!=null)throw new Exception("Apartment smoke",error);
    }
    private static void Smoke() {
        var before=Apartment();
        Check(GetModuleHandle("DQD.MIDI.Native.dll")==0,"native DLL initially unloaded");
        Assembly.Load("DQD.MIDI");
        Check(GetModuleHandle("DQD.MIDI.Native.dll")==0,"assembly load does not load native DLL");
        Check(Apartment()==before,"assembly load leaves caller apartment unchanged");
        ApartmentSmoke(false);ApartmentSmoke(true);
        Check(GetModuleHandle("DQD.MIDI.Native.dll")!=0,"pinned image remains loaded after contexts dispose");
        Report("B2-T1","actual unpackaged neutral native activation, both watchers, two caller conditions, recreate");
    }
    private static MidiEndpoint? Find(MidiContext c,string name,MidiDirection dir) {
        var inventory=c.GetInventory();
        if(!inventory.IsAuthoritative)throw new Exception($"Non-authoritative fixture inventory: {inventory.Diagnostic}");
        var matches=inventory.Endpoints.Where(e=>e.Direction==dir&&e.Name==name).ToArray();
        Check(matches.Length<=1,$"unambiguous fixture {dir}/{name}");
        return matches.SingleOrDefault();
    }
    private static MidiEndpoint Endpoint(MidiContext c,string name,MidiDirection dir) {
        MidiEndpoint? e=null;Until(()=>(e=Find(c,name,dir))!=null,$"watcher endpoint {dir}/{name}");return e!;
    }
    private static void Drain(MidiContext c){while(c.TryReadChange()!=null){}}
    private static MidiReception Read(MidiConnection c) {
        MidiReception? result=null;
        Until(()=>{
            if(c.Terminal is {} t)throw new Exception("Input terminal "+t);
            result=c.TryRead();return result.HasValue;
        },"MIDI input");return result!.Value;
    }
    private static uint Read(Peer p) {
        uint? result=null;Until(()=>(result=p.Read()).HasValue,"independent WinMM receiver");return result!.Value;
    }
    private static uint Pack(byte[] bytes) {
        uint value=0;
        for(int i=0;i<bytes.Length;i++)value|=(uint)bytes[i]<<(8*i);
        return value;
    }
    private static byte[][] Messages() {
        var result=new List<byte[]>();
        foreach(int channel in new[]{0,15})
        foreach(int family in Enumerable.Range(8,7)) {
            byte status=(byte)(family*16+channel);
            if(family is 12 or 13){result.Add([status,0]);result.Add([status,127]);}
            else {
                result.Add([status,0,127]);result.Add([status,127,0]);
                result.Add([status,13,91]);
            }
        }
        result.Add([0x90,60,0]);result.Add([0x8f,60,103]);result.Add([0xe0,127,127]);
        result.AddRange(Enumerable.Repeat(new byte[]{0xc0,0},16));
        return result.ToArray();
    }
    private static void Compare(MidiReception r,byte[] bytes,ulong sequence,long before,long after) {
        byte[] got=new byte[r.Message.Length];r.Message.CopyTo(got);
        Check(got.SequenceEqual(bytes),$"input expected {Convert.ToHexString(bytes)}, got {Convert.ToHexString(got)}");
        Check(r.Sequence==sequence,"connection sequence");
        Check(r.Timestamp>=before&&r.Timestamp<=after,$"QPC bracket ({before} <= {r.Timestamp} <= {after})");
    }
    private static void VirtualSuite(string a,string b,bool interactive) {
        Check(a!=b,"distinct fixture name");
        Console.WriteLine($"Virtual fixture A={a}; B={b}; explicitly selected virtual routes only.");
        using var c=Create();using var independent=Create();
        var ia=Endpoint(c,a,MidiDirection.Input);var ib=Endpoint(c,b,MidiDirection.Input);
        var oa=Endpoint(c,a,MidiDirection.Output);var ob=Endpoint(c,b,MidiDirection.Output);
        Check(!ia.SamePresenceAs(oa)&&!ia.SamePresenceAs(ib),"direction and route independent");
        c.Refresh();Check(ia.SamePresenceAs(Endpoint(c,a,MidiDirection.Input)),"refresh preserves selection");
        Throws<ArgumentException>(()=>c.OpenOutput(ia));Throws<MidiTransportException>(()=>c.OpenInput(ia,1));
        Throws<ArgumentException>(()=>independent.OpenInput(ia));
        Report("B2-T2","actual virtual inventory, exact unique names, direction, group and refresh");
        var sequence=Messages();
        using(var srcA=new Peer(a,false))
        using(var srcB=new Peer(b,false))
        using(var input=c.OpenInput(ia))
        using(var unaffected=c.OpenInput(ib))
        {
            long before=Stopwatch.GetTimestamp();
            foreach(var m in sequence)srcA.Send(m);
            srcB.Send(0xcf,127);
            Thread.Sleep(100); // intentional delayed read, never used as proof of event receipt
            for(int i=0;i<sequence.Length;i++) {
                var r=Read(input);Compare(r,sequence[i],(ulong)i+1,before,Stopwatch.GetTimestamp());
            }
            Compare(Read(unaffected),[0xcf,127],1,before,Stopwatch.GetTimestamp());
            Check(input.TryRead()==null,"no extra input");
            using var second=independent.OpenInput(Endpoint(independent,a,MidiDirection.Input));
            before=Stopwatch.GetTimestamp();srcA.Send(0x90,50,64);
            Compare(Read(second),[0x90,50,64],1,before,Stopwatch.GetTimestamp());
            Compare(Read(input),[0x90,50,64],(ulong)sequence.Length+1,before,Stopwatch.GetTimestamp());
            second.Dispose();
            before=Stopwatch.GetTimestamp();srcA.Send(0xf8);srcA.Send(0xe0,3,17);
            Compare(Read(input),[0xe0,3,17],(ulong)sequence.Length+2,before,Stopwatch.GetTimestamp());
            Report("B2-T3","real WinMM -> classic WinRT input, seven families, duplicate burst, delayed QPC, independent input/context");
            using var proc=Process.GetCurrentProcess();
            proc.Refresh();
            int handlesBefore=proc.HandleCount,threadsBefore=proc.Threads.Count;
            var cycles=Stopwatch.StartNew();
            for(int i=0;i<100;i++){
                using var cycle=independent.OpenInput(Endpoint(independent,a,MidiDirection.Input));
                before=Stopwatch.GetTimestamp();srcA.Send(0xc0,(byte)i);
                Compare(Read(cycle),[0xc0,(byte)i],1,before,Stopwatch.GetTimestamp());
                Compare(Read(input),[0xc0,(byte)i],(ulong)(sequence.Length+3+i),before,Stopwatch.GetTimestamp());
                cycle.Dispose();Check(cycle.Terminal?.Reason==TerminalReason.Closed,"close first terminal");
            }
            proc.Refresh();
            Console.WriteLine($"100 cycles elapsed={cycles.Elapsed}; process handles {handlesBefore}->{proc.HandleCount}; threads {threadsBefore}->{proc.Threads.Count} (process-wide measurements)");
            Report("B2-T7","100 real receive/open/close cycles with unaffected independent context; no native callback cessation claim");
            for(int i=0;i<2000;i++)srcA.Send(0xc0,(byte)(i&127));
            Until(()=>input.Terminal!=null,"capture saturation while paused");
            Check(input.Terminal?.Reason==TerminalReason.Overload&&input.TryRead()==null,"overload fences queued data");
            before=Stopwatch.GetTimestamp();srcB.Send(0x90,51,64);
            Compare(Read(unaffected),[0x90,51,64],2,before,Stopwatch.GetTimestamp());
            Report("B2-T8","actual capture saturation, first terminal and unaffected input");
        }
        using(var sinkA=new Peer(a,true))
        using(var sinkB=new Peer(b,true))
        using(var output=c.OpenOutput(oa))
        using(var other=c.OpenOutput(ob)) {
            Check(sinkA.Read()==null&&sinkB.Read()==null,"no unsolicited output at open");
            foreach(var bytes in sequence){
                output.Send(MidiMessage.FromBytes(bytes));
                Check(Read(sinkA)==Pack(bytes),"WinMM received exact packed short message");
            }
            other.Send(new MidiMessage(0xcf,127));Check(Read(sinkB)==0x7fcf,"explicit second output");
            Check(sinkA.Read()==null&&sinkB.Read()==null,"no extra or cross-route bytes");
            Throws<ArgumentException>(()=>output.Send(default));
            Throws<InvalidOperationException>(()=>output.TryRead());
            output.Dispose();
            Throws<MidiTransportException>(()=>output.Send(new MidiMessage(0xc0,0)));
            Report("B2-T4","real WinRT output -> independent WinMM receivers, exact packed bytes and direction");
        }
        if(interactive)Topology(c,a,b);
        else Console.WriteLine("B2-T5: UNEXERCISED (run interactive fixture removal/recreation)");
        Console.WriteLine("B2-T6: actual controlled native async barriers not exercised by this consumer");
        using var idle=Create();
        using var cancel=new CancellationTokenSource();
        using var started=new ManualResetEventSlim();
        var waiting=Task.Run(()=>Throws<OperationCanceledException>(()=>{
            started.Set();
            while(true)idle.WaitForActivity(idle.ActivityVersion,cancel.Token);
        }));
        Check(started.Wait(Timeout),"activity waiter started");
        cancel.Cancel();Check(waiting.Wait(Timeout),"activity cancellation completes");
    }
    private static void Topology(MidiContext c,string a,string b) {
        var oldIn=Endpoint(c,a,MidiDirection.Input);var oldOut=Endpoint(c,a,MidiDirection.Output);
        var other=Endpoint(c,b,MidiDirection.Input);
        using var input=c.OpenInput(oldIn);using var output=c.OpenOutput(oldOut);
        using var unaffected=c.OpenInput(other);using var senderB=new Peer(b,false);
        using(var senderA=new Peer(a,false))senderA.Send(0xc0,55);
        Drain(c);
        Console.WriteLine($"Remove ONLY loopMIDI fixture '{a}', leaving '{b}' running, then press Enter.");
        Check(Console.ReadLine()!=null,"operator confirmation");
        Until(()=>input.Terminal!=null&&output.Terminal!=null,"native removal while change stream held");
        Check(input.Terminal?.Reason==TerminalReason.EndpointLost&&output.Terminal?.Reason==TerminalReason.EndpointLost,"observed removal terminal");
        Check(input.TryRead()==null,"stale queued data fenced");
        Throws<MidiTransportException>(()=>c.OpenInput(oldIn));
        Throws<MidiTransportException>(()=>output.Send(new MidiMessage(0xc0,0)));
        long before=Stopwatch.GetTimestamp();senderB.Send(0xc0,33);
        Compare(Read(unaffected),[0xc0,33],1,before,Stopwatch.GetTimestamp());
        Console.WriteLine($"Recreate ONLY '{a}' with the exact same name, then press Enter.");
        Check(Console.ReadLine()!=null,"operator confirmation");
        var nextIn=Endpoint(c,a,MidiDirection.Input);var nextOut=Endpoint(c,a,MidiDirection.Output);
        Check(!oldIn.SamePresenceAs(nextIn)&&!oldOut.SamePresenceAs(nextOut),"fresh observed presence");
        Check(other.SamePresenceAs(Endpoint(c,b,MidiDirection.Input)),"unaffected presence");
        Console.WriteLine($"old detail={oldIn.Detail}; recreated detail={nextIn.Detail}");
        Throws<MidiTransportException>(()=>c.OpenOutput(oldOut));
        using var sink=new Peer(a,true);
        Throws<MidiTransportException>(()=>output.Send(new MidiMessage(0xc0,56)));
        using var current=c.OpenOutput(nextOut);current.Send(new MidiMessage(0xc0,57));
        Check(Read(sink)==0x39c0,"new generation reaches replacement; stale bytes not delivered");
        Check(sink.Read()==null,"no extra replacement route bytes");
        var changes=new List<MidiTopologyChange>();while(c.TryReadChange() is {} change)changes.Add(change);
        Check(changes.Any(ch=>ch.Kind==TopologyChangeKind.Removed&&oldIn.SamePresenceAs(ch.Endpoint)),"queued removal retained");
        Check(changes.Any(ch=>ch.Kind==TopologyChangeKind.Upsert&&nextIn.SamePresenceAs(ch.Endpoint)),"queued replacement retained");
        Report("B2-T5","actual virtual removal/recreation, held topology drain, stale output rejected and unaffected route");
    }
    private static int Main(string[] args) {
        try {
            uint size=0;int package=GetCurrentPackageFullName(ref size,0);
            Console.WriteLine($"OS={Environment.OSVersion}; runtime={RuntimeInformation.FrameworkDescription}; process={RuntimeInformation.ProcessArchitecture}; OS architecture={RuntimeInformation.OSArchitecture}; Stopwatch.Frequency={Stopwatch.Frequency}; package status={package}");
            Check(package==15700,"unpackaged consumer");
            Check(RuntimeInformation.ProcessArchitecture==RuntimeInformation.OSArchitecture,"native process architecture");
            Smoke();
            if(args.Length>=2)VirtualSuite(args[0],args[1],args.Contains("--interactive"));
            else Console.WriteLine("B2-T2–T8 actual I/O UNEXERCISED: no explicitly selected virtual fixture.");
            Console.WriteLine($"DONE; assertions={assertions}");return 0;
        }catch(Exception ex){Console.Error.WriteLine(ex);return 1;}
    }
}
