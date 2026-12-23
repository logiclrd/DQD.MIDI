using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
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
        if(sta){
            if(!OperatingSystem.IsWindows())throw new PlatformNotSupportedException("Windows qualification consumer");
            worker.SetApartmentState(ApartmentState.STA);
        }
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
        ApartmentSmoke(false);ApartmentSmoke(true); // no process preparation required
        var beforePreparation=Apartment();
        for(int i=0;i<10;i++)Check(MidiContext.TryInitializeProcess(_=>throw new Exception("no-op preparation dispatched")).IsInitialized,"no-op process preparation");
        Check(Apartment()==beforePreparation,"preparation leaves caller apartment unchanged");
        ApartmentSmoke(false);ApartmentSmoke(true);
        Check(GetModuleHandle("DQD.MIDI.Native.dll")!=0,"pinned image remains loaded after contexts dispose");
        Report("B2-T1","actual unpackaged neutral native activation, both watchers, two caller conditions, recreate");
    }
    // Fixture selection deliberately does not derive an input/output association
    // from WinRT display names, interface ID spelling or enumeration ordinals.
    // Observe one operator-created virtual port at a time against a stable
    // baseline, then use its exact directional ID in other contexts.
    private sealed record Pair(string Name,MidiEndpoint Input,MidiEndpoint Output);
    private static string NativeId(MidiEndpoint endpoint) {
        string prefix=endpoint.Direction==MidiDirection.Input?"WinRT input #":"WinRT output #";
        int separator=endpoint.Detail.IndexOf(": ",StringComparison.Ordinal);
        Check(endpoint.Detail.StartsWith(prefix,StringComparison.Ordinal)&&separator>=prefix.Length&&
            separator+2<endpoint.Detail.Length&&Encoding.UTF8.GetByteCount(endpoint.Detail)<509,
            "complete untruncated WinRT ID in test detail");
        return endpoint.Detail[(separator+2)..];
    }
    private static MidiEndpoint[] Endpoints(MidiContext c) {
        var inventory=c.GetInventory();
        if(!inventory.IsAuthoritative)throw new Exception($"Non-authoritative fixture inventory: {inventory.Diagnostic}");
        return inventory.Endpoints.ToArray();
    }
    private static MidiEndpoint Endpoint(MidiContext c,string id,MidiDirection dir) {
        MidiEndpoint? e=null;
        Until(()=>{
            var matches=Endpoints(c).Where(x=>x.Direction==dir&&
                x.Detail.EndsWith(": "+id,StringComparison.Ordinal)).ToArray();
            Check(matches.Length<=1,"unambiguous exact WinRT fixture ID");
            e=matches.SingleOrDefault();
            if(e!=null)Check(NativeId(e)==id,"exact complete ID");
            return e!=null;
        },$"watcher endpoint {dir}/{id}");
        return e!;
    }
    // The original WinMM process may retain old enumeration entries while a
    // different port is open. Keep B's original handle alive and use a newly
    // launched WinMM-only peer to enumerate/open the replacement fixture.
    private sealed class PeerChild : IDisposable {
        private readonly Process process;
        internal PeerChild(string mode,string name) {
            string host=Environment.ProcessPath??throw new InvalidOperationException("Missing qualification process path");
            var start=new ProcessStartInfo(host) { UseShellExecute=false, RedirectStandardOutput=true };
            if(string.Equals(Path.GetFileNameWithoutExtension(host),"dotnet",StringComparison.OrdinalIgnoreCase))
                start.ArgumentList.Add(typeof(Program).Assembly.Location);
            start.ArgumentList.Add(mode);
            start.ArgumentList.Add(name);
            process=Process.Start(start)??throw new InvalidOperationException("Could not launch independent WinMM peer");
        }
        internal string Line() {
            string line=process.StandardOutput.ReadLineAsync().WaitAsync(Timeout).GetAwaiter().GetResult()
                ??throw new InvalidOperationException("Independent WinMM peer exited before its reply");
            return line;
        }
        internal void Finish() {
            Check(process.WaitForExit((int)Timeout.TotalMilliseconds),"independent WinMM peer exits");
            Check(process.ExitCode==0,$"independent WinMM peer exit code {process.ExitCode}");
        }
        public void Dispose() {
            try {
                if(!process.HasExited) {
                    try {process.Kill();} catch(InvalidOperationException) when(process.HasExited) {}
                    process.WaitForExit((int)Timeout.TotalMilliseconds);
                }
            } finally {process.Dispose();}
        }
    }
    private static (int Receivers,int Senders) FixtureCounts(string name,bool fresh) {
        if(!fresh)return (Peer.Count(name,true),Peer.Count(name,false));
        using var child=new PeerChild("--peer-count",name);
        string reply=child.Line();
        var fields=reply.Split(' ');
        Check(fields.Length==3&&fields[0]=="COUNT",$"fresh WinMM peer count reply: {reply}");
        int receivers=int.Parse(fields[1],System.Globalization.CultureInfo.InvariantCulture);
        int senders=int.Parse(fields[2],System.Globalization.CultureInfo.InvariantCulture);
        child.Finish();
        return (receivers,senders);
    }
    private static Pair AddFixture(MidiContext c,string name,bool freshPeer=false) {
        Check(FixtureCounts(name,freshPeer)==(0,0),
            $"WinMM fixture '{name}' must be absent before creation");
        var baseline=Endpoints(c);
        Console.WriteLine($"Create ONLY the loopMIDI virtual port '{name}', leave all other devices unchanged, then press Enter.");
        Check(Console.ReadLine()!=null,"operator confirmation");
        MidiEndpoint? input=null,output=null;
        Until(()=>{
            var current=Endpoints(c);
            Check(baseline.All(old=>current.Any(e=>old.SamePresenceAs(e))),"every baseline presence remains");
            var added=current.Where(e=>!baseline.Any(old=>old.SamePresenceAs(e))).ToArray();
            var inputs=added.Where(e=>e.Direction==MidiDirection.Input).ToArray();
            var outputs=added.Where(e=>e.Direction==MidiDirection.Output).ToArray();
            Check(inputs.Length<=1&&outputs.Length<=1,"one newly created virtual route per direction; no ambiguous delta");
            input=inputs.SingleOrDefault();output=outputs.SingleOrDefault();
            if(input!=null)Check(Peer.IsFixtureName(input.Name,name),$"new input label '{input.Name}' corroborates fixture '{name}'");
            if(input==null||output==null)return false;
            var (receivers,senders)=FixtureCounts(name,freshPeer);
            Check(receivers<=1&&senders<=1,"unique independent WinMM fixture names");
            return receivers==1&&senders==1;
        },$"isolated watcher add and independent WinMM peer for '{name}'");
        var selectedInput=input??throw new InvalidOperationException("Missing input");
        var selectedOutput=output??throw new InvalidOperationException("Missing output");
        Console.WriteLine($"Selected {name}: input '{selectedInput.Name}' ID={NativeId(selectedInput)}; output '{selectedOutput.Name}' ID={NativeId(selectedOutput)}");
        return new(name,selectedInput,selectedOutput);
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
        string map=Path.Combine(AppContext.BaseDirectory,"b2-fixture-a.ids");
        Console.WriteLine($"Virtual fixture A={a}; B={b}; start with BOTH absent. Only isolated newly created virtual routes will receive output.");
        using var c=Create();
        Check(Peer.Count(a,true)==0&&Peer.Count(a,false)==0&&Peer.Count(b,true)==0&&Peer.Count(b,false)==0,
            "remove both named loopMIDI fixture ports before running the suite");
        var pairA=AddFixture(c,a);var pairB=AddFixture(c,b);
        var ia=pairA.Input;var ib=pairB.Input;var oa=pairA.Output;var ob=pairB.Output;
        string inputAId=NativeId(ia);
        using var independent=Create();
        Check(!ia.SamePresenceAs(oa)&&!ia.SamePresenceAs(ib),"direction and route independent");
        c.Refresh();Check(ia.SamePresenceAs(Endpoint(c,inputAId,MidiDirection.Input)),"refresh preserves selection");
        Throws<ArgumentException>(()=>c.OpenOutput(ia));Throws<MidiTransportException>(()=>c.OpenInput(ia,1));
        Throws<ArgumentException>(()=>independent.OpenInput(ia));
        Report("B2-T2","actual isolated virtual-port adds, exact IDs, direction, group and refresh");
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
            using var second=independent.OpenInput(Endpoint(independent,inputAId,MidiDirection.Input));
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
                using var cycle=independent.OpenInput(Endpoint(independent,inputAId,MidiDirection.Input));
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
        if(interactive)pairA=Topology(c,pairA,pairB);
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
        // Publish exact *current* IDs only on a successful full consumer run.
        File.WriteAllLines(map,new[]{NativeId(pairA.Input),NativeId(pairA.Output)},new UTF8Encoding(false));
        Console.WriteLine($"Current exact fixture A IDs saved to {map} for native fault tests.");
    }
    private static Pair Topology(MidiContext c,Pair pairA,Pair pairB) {
        string a=pairA.Name,b=pairB.Name;
        var oldIn=pairA.Input;var oldOut=pairA.Output;
        var other=pairB.Input;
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
        Console.WriteLine("B2-T5: both lost terminals, stale input/open/output guards and original B connection verified.");
        string oldInId=NativeId(oldIn),oldOutId=NativeId(oldOut);
        Until(()=>Endpoints(c).All(e=>!(e.Direction==MidiDirection.Input&&e.Detail.EndsWith(": "+oldInId,StringComparison.Ordinal))&&
            !(e.Direction==MidiDirection.Output&&e.Detail.EndsWith(": "+oldOutId,StringComparison.Ordinal))),
            "both old directional WinRT IDs absent before recreation");
        Throws<MidiTransportException>(()=>c.OpenOutput(oldOut));
        (int Receivers,int Senders) counts=(-1,-1);
        try {
            Until(()=>{
                counts=FixtureCounts(a,true);
                if(counts!=(0,0))Thread.Sleep(150); // retry fresh enumeration without a process-launch spin
                return counts==(0,0);
            },"fresh independent peer observes removed fixture");
        } catch(TimeoutException) {
            Console.WriteLine($"Fresh WinMM process still enumerates removed '{a}': receivers={counts.Receivers}; senders={counts.Senders}");
            throw;
        }
        Console.WriteLine($"Confirmed both old WinRT IDs absent and fresh WinMM process sees no '{a}' peer.");
        var replacement=AddFixture(c,a,true);
        var nextIn=replacement.Input;var nextOut=replacement.Output;
        Check(!oldIn.SamePresenceAs(nextIn)&&!oldOut.SamePresenceAs(nextOut),"fresh observed presence");
        Check(other.SamePresenceAs(Endpoint(c,NativeId(other),MidiDirection.Input)),"unaffected presence");
        Console.WriteLine($"old input detail={oldIn.Detail}; recreated input detail={nextIn.Detail}; exact ID reused={oldInId==NativeId(nextIn)}");
        Console.WriteLine($"old output detail={oldOut.Detail}; recreated output detail={nextOut.Detail}; exact ID reused={oldOutId==NativeId(nextOut)}");
        Throws<MidiTransportException>(()=>c.OpenInput(oldIn));
        Throws<MidiTransportException>(()=>c.OpenOutput(oldOut));
        using(var sink=new PeerChild("--peer-receive",a)) {
            // The independent child must have opened the fresh fixture before
            // any attempt to send through the old or replacement connection.
            Console.WriteLine(sink.Line()); // independent peer's selected index
            Check(sink.Line()=="READY","replacement receiver opened in fresh process");
            Throws<MidiTransportException>(()=>output.Send(new MidiMessage(0xc0,56)));
            using var current=c.OpenOutput(nextOut);current.Send(new MidiMessage(0xc0,57));
            Check(sink.Line()=="RECEIVED 000039C0","new generation reaches replacement; stale bytes not delivered");
            sink.Finish(); // child also asserts no extra bytes
        }
        before=Stopwatch.GetTimestamp();
        using(var current=c.OpenInput(nextIn))
        using(var source=new PeerChild("--peer-send",a)) {
            // Open the new input first, with both obsolete connection holders
            // still alive. Bracket the independent process's actual MIDI send.
            Console.WriteLine(source.Line());
            Check(source.Line()=="SENT","replacement sender completed");
            source.Finish();
            Compare(Read(current),[0xc0,58],1,before,Stopwatch.GetTimestamp());
            Check(input.TryRead()==null&&input.Terminal?.Reason==TerminalReason.EndpointLost,"old input not revived by replacement");
        }
        before=Stopwatch.GetTimestamp();senderB.Send(0xc0,34);
        Compare(Read(unaffected),[0xc0,34],2,before,Stopwatch.GetTimestamp());
        var changes=new List<MidiTopologyChange>();while(c.TryReadChange() is {} change)changes.Add(change);
        Check(changes.Any(ch=>ch.Kind==TopologyChangeKind.Removed&&oldIn.SamePresenceAs(ch.Endpoint)),"queued removal retained");
        Check(changes.Any(ch=>ch.Kind==TopologyChangeKind.Removed&&oldOut.SamePresenceAs(ch.Endpoint)),"queued output removal retained");
        Check(changes.Any(ch=>ch.Kind==TopologyChangeKind.Upsert&&nextIn.SamePresenceAs(ch.Endpoint)),"queued replacement retained");
        Check(changes.Any(ch=>ch.Kind==TopologyChangeKind.Upsert&&nextOut.SamePresenceAs(ch.Endpoint)),"queued output replacement retained");
        Report("B2-T5","actual virtual removal/recreation, held topology drain, fresh input/output, stale guards and unaffected route");
        return replacement;
    }
    // These narrowly scoped child modes never activate DQD.MIDI. They
    // provide fresh independent WinMM enumeration and byte oracles only.
    private static bool RunPeerMode(string[] args) {
        if(args.Length!=2)return false;
        switch(args[0]) {
            case "--peer-count":
                Console.WriteLine($"COUNT {Peer.Count(args[1],true)} {Peer.Count(args[1],false)}");
                return true;
            case "--peer-receive":
                using(var sink=new Peer(args[1],true)) {
                    Console.WriteLine("READY");
                    Console.WriteLine($"RECEIVED {Read(sink):X8}");
                    Check(sink.Read()==null,"no extra replacement route bytes");
                }
                return true;
            case "--peer-send":
                using(var source=new Peer(args[1],false)) {
                    source.Send(0xc0,58);
                    Console.WriteLine("SENT");
                }
                return true;
            default:return false;
        }
    }
    private static int Main(string[] args) {
        try {
            if(RunPeerMode(args))return 0;
            uint size=0;int package=GetCurrentPackageFullName(ref size,0);
            Console.WriteLine($"OS={Environment.OSVersion}; runtime={RuntimeInformation.FrameworkDescription}; process={RuntimeInformation.ProcessArchitecture}; OS architecture={RuntimeInformation.OSArchitecture}; Stopwatch.Frequency={Stopwatch.Frequency}; package status={package}");
            Check(package==15700,"unpackaged consumer");
            Check(RuntimeInformation.ProcessArchitecture==RuntimeInformation.OSArchitecture,"native process architecture");
            if(args.Contains("--prepare-first")){
                var before=Apartment();
                using var process=Process.GetCurrentProcess();
                var threads=process.Threads.Count;
                for(int i=0;i<20;i++)Check(MidiContext.TryInitializeProcess(_=>throw new Exception("no-op preparation dispatched")).IsInitialized,"preparation before any native context");
                Check(Apartment()==before,"no-op prep does not initialize caller apartment");
                process.Refresh();
                Console.WriteLine($"Preparation-only process threads before/after={threads}/{process.Threads.Count}");
                ApartmentSmoke(false);ApartmentSmoke(true);
                return 0;
            }
            if(args.Length>=2)File.Delete(Path.Combine(AppContext.BaseDirectory,"b2-fixture-a.ids"));
            Smoke();
            if(args.Length>=2)VirtualSuite(args[0],args[1],args.Contains("--interactive"));
            else Console.WriteLine("B2-T2–T8 actual I/O UNEXERCISED: no explicitly selected virtual fixture.");
            Console.WriteLine($"DONE; assertions={assertions}");return 0;
        }catch(Exception ex){Console.Error.WriteLine(ex);return 1;}
    }
}
