using System.Diagnostics;
using System.Runtime.InteropServices;
using DQD.MIDI;

// Ordinary consumer: no InternalsVisibleTo, resolver, fake table or test API.
// The separate peer is merely an independent native ALSA stimulus/oracle.
internal sealed class Peer : IDisposable
{
    private const string Lib = "dqd_linux_peer";
    internal const uint Read=1, Write=2, SubsRead=32, SubsWrite=64, Private=128, Inactive=256;
    internal const uint Source=Read|SubsRead, Sink=Write|SubsWrite, Both=Source|Sink, Midi=2, Application=1<<20;
    [DllImport(Lib)] private static extern int peer_open(out nint handle);
    [DllImport(Lib)] private static extern int peer_close(nint handle);
    [DllImport(Lib)] private static extern int peer_port(nint handle,int port,[MarshalAs(UnmanagedType.LPUTF8Str)] string name,uint caps,uint type);
    [DllImport(Lib)] private static extern int peer_change(nint handle,int port,[MarshalAs(UnmanagedType.LPUTF8Str)] string name,uint caps);
    [DllImport(Lib)] private static extern int peer_delete(nint handle,int port);
    [DllImport(Lib)] private static extern int peer_route(nint handle,int port,int source,int index);
    [DllImport(Lib)] private static extern int peer_caps(nint handle,int address);
    [DllImport(Lib)] private static extern int peer_send(nint handle,int port,byte[] bytes,int length,int direct);
    [DllImport(Lib)] private static extern int peer_read(nint handle,[Out] byte[] bytes,out int source,out int dest);
    [DllImport(Lib)] private static extern int peer_malformed(nint handle,int port);
    [DllImport(Lib)] private static extern int peer_invalid_name(nint handle,int port);
    [DllImport(Lib)] private static extern int peer_exclusive(nint handle,int source,int sink,int connect);
    [DllImport(Lib)] private static extern int peer_version([Out] byte[] bytes,int cap);
    private nint handle;
    internal int Client { get; }
    internal static int TryOpen(out Peer? peer)
    {
        int rc=peer_open(out nint p);peer=rc<0?null:new Peer(p,rc);return rc;
    }
    private Peer(nint p,int client){handle=p;Client=client;}
    internal static Peer Open(){int rc=TryOpen(out Peer? p);return p??throw new Exception($"peer open {rc}");}
    internal static string Version {get{byte[] b=new byte[128];int n=peer_version(b,b.Length);return System.Text.Encoding.UTF8.GetString(b,0,n);}}
    internal int Address(int port)=>Client*256+port;
    internal void Port(int port,string name,uint caps,uint type=Midi)=>Program.Check(peer_port(handle,port,name,caps,type)==port,"create fixture port");
    internal void Change(int port,string name,uint caps)=>Program.Ok(peer_change(handle,port,name,caps),"change fixture port");
    internal void Delete(int port)=>Program.Ok(peer_delete(handle,port),"delete fixture port");
    internal int Route(int port,bool source,int index=0)=>peer_route(handle,port,source?1:0,index);
    internal int Caps(int address)=>peer_caps(handle,address);
    internal int RawSend(int port,byte[] bytes,int direct=-1)=>peer_send(handle,port,bytes,bytes.Length,direct);
    internal void Send(int port,byte[] bytes,int direct=-1)=>Program.Ok(RawSend(port,bytes,direct),"fixture send");
    internal int Malformed(int port)=>peer_malformed(handle,port);
    internal int InvalidName(int port)=>peer_invalid_name(handle,port);
    internal int Exclusive(int source,int sink,bool connect)=>peer_exclusive(handle,source,sink,connect?1:0);
    internal (byte[] Bytes,int Source,int Dest)? ReadMessage()
    {
        byte[] b=new byte[3];int rc=peer_read(handle,b,out int source,out int dest);
        Program.Ok(rc,"fixture read");return rc==0?null:(b[..rc],source,dest);
    }
    public void Dispose(){if(handle!=0){nint p=handle;handle=0;Program.Ok(peer_close(p),"fixture close");}}
}
internal static class Program
{
    private static int assertions;
    private static readonly TimeSpan Timeout=TimeSpan.FromSeconds(8);
    internal static void Check(bool pass,string name="")
    {Interlocked.Increment(ref assertions);if(!pass)throw new Exception("Assertion failed: "+name);}
    internal static void Ok(int code,string op)=>Check(code>=0,$"{op}: {code}");
    private static T Throws<T>(Action action) where T:Exception
    {try{action();}catch(T ex){Check(true);return ex;}throw new Exception("Expected "+typeof(T).Name);}
    private static void Until(Func<bool> condition,string label)
    {
        var end=Stopwatch.StartNew();
        while(!condition()){if(end.Elapsed>Timeout)throw new TimeoutException(label);Thread.Sleep(1);}
    }
    private static void Report(string test,string scope)=>Console.WriteLine($"{test}: PASS ({scope}); assertions={assertions}");
    private static MidiContext Context()=>MidiContext.TryCreate() is { Context: {} c } ? c : throw new Exception("production context unavailable");
    private static MidiEndpoint? Find(MidiContext c,Peer p,int port,MidiDirection dir)=>
        c.GetInventory().Endpoints.SingleOrDefault(e=>e.Direction==dir&&e.Detail.StartsWith($"ALSA {p.Client}:{port} —",StringComparison.Ordinal));
    private static MidiEndpoint Get(MidiContext c,Peer p,int port,MidiDirection dir)
    {
        MidiEndpoint? result=null;Until(()=> (result=Find(c,p,port,dir))!=null,$"endpoint {p.Client}:{port} {dir}");
        return result!;
    }
    private static void Drain(MidiContext c){while(c.TryReadChange()!=null){}}
    private static MidiReception Receive(MidiConnection c)
    {
        MidiReception? value=null;
        Until(()=>{if(c.Terminal is {} t)throw new Exception($"unexpected input terminal {t}");value=c.TryRead();return value.HasValue;},"input receive");
        return value!.Value;
    }
    private static (byte[] Bytes,int Source,int Dest) PeerReceive(Peer p)
    {
        (byte[] Bytes,int Source,int Dest)? value=null;
        Until(()=> (value=p.ReadMessage()).HasValue,"peer receive");return value!.Value;
    }
    private static int SeqFds()=>Directory.EnumerateFiles("/proc/self/fd").Count(path=>
    {
        try{return new FileInfo(path).LinkTarget?.Contains("/dev/snd/seq",StringComparison.Ordinal)==true;}
        catch(IOException){return false;}
    });
    private static int Threads()=>int.Parse(File.ReadLines("/proc/self/status").Single(s=>s.StartsWith("Threads:")).Split((char[]?)null,StringSplitOptions.RemoveEmptyEntries)[1]);
    private static byte[][] Messages()
    {
        var messages=new List<byte[]>();
        foreach(int channel in new[]{0,15})
        foreach(int family in Enumerable.Range(8,7))
        {
            byte status=(byte)(family*16+channel);
            if(family is 12 or 13){messages.Add([status,0]);messages.Add([status,127]);}
            else{messages.Add([status,0,0]);messages.Add([status,127,127]);messages.Add([status,1,64]);}
        }
        messages.Add([0x80,66,35]);messages.Add([0x90,66,0]);messages.Add([0xe0,1,64]);
        messages.Add([0xc0,0]);messages.Add([0xcf,127]);
        for(int i=0;i<12;i++)messages.Add([0x90,42,5]);
        return messages.ToArray();
    }
    public static int Main(string[] args)
    {
        Console.WriteLine($"OS={RuntimeInformation.OSDescription}; arch={RuntimeInformation.ProcessArchitecture}; runtime={RuntimeInformation.FrameworkDescription}; Stopwatch={Stopwatch.Frequency}; ALSA={Peer.Version}");
        int fdBefore=SeqFds(),threadsBefore=Threads();
        Check(typeof(MidiContext).Assembly.GetName().Name=="DQD.MIDI"&&SeqFds()==fdBefore,"assembly load does not open sequencer");
        if(args.Contains("--prepare-first")){
            for(int i=0;i<20;i++)
                Check(MidiContext.TryInitializeProcess(_=>throw new Exception("no-op preparation dispatched")).IsInitialized&&SeqFds()==fdBefore,"process prep before any context leaves sequencer closed");
            Console.WriteLine($"Prepare-first only: seq-fds={SeqFds()}, threads before/after={threadsBefore}/{Threads()}");
            var initialized=MidiContext.TryCreate();
            if(initialized.Context is {} prepared){
                using(prepared)Check(prepared.GetInventory().IsAuthoritative,"prepared ordinary context");
                Until(()=>SeqFds()==fdBefore,"prepared context descriptors released");
            } else Check(initialized.Error?.Diagnostic is { NativeDomain:7, NativeCode:<0, Operation:"initialize" },"actual native service unavailability after preparation");
            return 0;
        }
        var available=MidiContext.TryCreate();
        int peerRc=Peer.TryOpen(out Peer? peer);
        if(!available.IsAvailable)
        {
            peer?.Dispose();
            Console.WriteLine($"Availability error: {available.Error?.Failure}; {available.Error?.Diagnostic}; independent peer={peerRc}");
            Check(peerRc<0&&available.Error?.Diagnostic is { NativeDomain:7, NativeCode:<0, Operation:"initialize" },"actual native unavailability, not loader/empty/inventory error");
            Check(SeqFds()==fdBefore,"partial init did not leak");
            for(int i=0;i<10;i++)Check(MidiContext.TryInitializeProcess(_=>throw new Exception("no-op preparation dispatched")).IsInitialized&&SeqFds()==fdBefore,"no-op preparation");
            var afterPreparation=MidiContext.TryCreate();
            using(afterPreparation.Context)
                Check(!afterPreparation.IsAvailable&&afterPreparation.Error?.Diagnostic is { NativeDomain:7, NativeCode:<0, Operation:"initialize" },"same service-unavailable result after prep");
            Check(SeqFds()==fdBefore,"prep/unavailable create did not leak");
            Report("B1-T1","native load and actual unavailability");
            Console.WriteLine("NATIVE I/O NOT EXECUTED (exit 77)");return 77;
        }
        using(peer!)
        using(var c=available.Context!)
        {
            Check(peerRc>=0&&peer!=null,"independent ALSA peer available");
            var p=peer!;
            Check(c.GetInventory().IsAuthoritative,"initial inventory");
            p.Port(0,"鍵盤 duplicate",Peer.Both);
            p.Port(1,"鍵盤 duplicate",Peer.Both);
            p.Port(2,"fixture non MIDI",Peer.Both,Peer.Application);
            p.Port(3,"fixture inactive",Peer.Both|Peer.Inactive);
            p.Port(4,"fixture private",Peer.Both|Peer.Private);
            p.Port(5,"fixture incomplete capability",Peer.Read);
            p.Port(6,"fixture UMP endpoint",Peer.Both|(1u<<9),1u<<7);
            var source=Get(c,p,0,MidiDirection.Input);var sink=Get(c,p,0,MidiDirection.Output);
            var stableSource=Get(c,p,1,MidiDirection.Input);var otherSink=Get(c,p,1,MidiDirection.Output);
            using(var second=Context())
            {
                Check(second.GetInventory().IsAuthoritative&&Get(second,p,0,MidiDirection.Input).Name==source.Name,"subscribe-before-initial enumeration");
                Check(!Get(second,p,0,MidiDirection.Input).SamePresenceAs(source),"independent context");
                using var secondInput=second.OpenInput(Get(second,p,0,MidiDirection.Input));
                Check(c.GetInventory().Endpoints.All(e=>!e.Name.StartsWith("DQD.MIDI",StringComparison.Ordinal)),"own private ports filtered");
                Check(second.GetInventory().Endpoints.All(e=>!e.Name.StartsWith("DQD.MIDI",StringComparison.Ordinal)),"other context private ports filtered");
                Throws<ArgumentException>(()=>second.OpenInput(source));
                secondInput.Dispose();
            }
            Report("B1-T1","real context and independent context teardown");
            Check(source.Name==stableSource.Name&&source.Detail!=stableSource.Detail&&!source.SamePresenceAs(stableSource),"Unicode duplicate disambiguation");
            Check(!source.SamePresenceAs(sink),"directional identity");
            foreach(int i in new[]{2,3,4,5,6})foreach(var dir in Enum.GetValues<MidiDirection>())
                Check(Find(c,p,i,dir)==null,$"filter {i}/{dir}");
            int invalidName=p.InvalidName(7);
            if(invalidName>=0)
            {
                var name=Get(c,p,7,MidiDirection.Input).Name;
                Check(name=="bad\ufffd","invalid UTF-8 replacement");
                p.Delete(7);
            }
            else Console.WriteLine($"UNEXERCISED invalid UTF-8 port: kernel returned {invalidName}");
            Check(source.AddressableGroups==1&&source.SupportedGroups==1&&source.UnsupportedGroups==65534,"group zero only");
            Throws<MidiTransportException>(()=>c.OpenInput(source,1));
            Throws<ArgumentOutOfRangeException>(()=>c.OpenInput(source,16));
            Drain(c);p.Change(0,"renamed",Peer.Both);
            Until(()=>Find(c,p,0,MidiDirection.Input)?.Name=="renamed","rename observed");
            Check(Get(c,p,0,MidiDirection.Input).SamePresenceAs(source),"rename stable");
            p.Change(0,"renamed",Peer.Sink);
            Until(()=>Find(c,p,0,MidiDirection.Input)==null,"direction removed");
            Check(Get(c,p,0,MidiDirection.Output).SamePresenceAs(sink)&&Get(c,p,1,MidiDirection.Input).SamePresenceAs(stableSource),"unaffected direction and port");
            p.Change(0,"renamed",Peer.Both);
            var replacement=Get(c,p,0,MidiDirection.Input);
            Check(!source.SamePresenceAs(replacement),"direction reappearance fresh");
            c.Refresh();
            var kinds=new List<TopologyChangeKind>();while(c.TryReadChange() is {} change)kinds.Add(change.Kind);
            Check(kinds.Contains(TopologyChangeKind.Removed)&&kinds.Contains(TopologyChangeKind.Upsert),"refresh retained transitions");
            Throws<MidiTransportException>(()=>c.OpenInput(source));source=replacement;
            Report("B1-T2","directional filtering, rename, eligibility, history");
            using(var i=c.OpenInput(source))
            using(var dup=c.OpenInput(source))
            using(var stable=c.OpenInput(stableSource))
            using(var o=c.OpenOutput(sink))
            {
                int localIn=p.Route(0,true),localOut=p.Route(0,false);
                Check(localIn>=0&&localOut>=0&&p.Route(0,true,1)>=0,"two distinct subscriptions");
                Check(p.Caps(localIn)==(int)(Peer.Write|Peer.Private)&&p.Caps(localOut)==(int)(Peer.Read|Peer.Private),"private caps");
                var messages=Messages();ulong versionBefore=c.ActivityVersion;long before=Stopwatch.GetTimestamp();
                foreach(var bytes in messages)p.Send(0,bytes);
                p.Send(0,[0xf8]);p.Send(0,[0x90,7,8]);
                // No consumer read until both streams have signalled the expected
                // number of ingress activities; then deliberately delay draining.
                Until(()=>c.ActivityVersion>=versionBefore+2*(ulong)(messages.Length+1),"capture queued before drain");
                Thread.Sleep(40);
                long drainStart=Stopwatch.GetTimestamp();
                for(int j=0;j<messages.Length+1;j++)
                {
                    byte[] expectedBytes=j==messages.Length?[0x90,7,8]:messages[j];
                    var expected=MidiMessage.FromBytes(expectedBytes);
                    foreach(var connection in new[]{i,dup})
                    {
                        var value=Receive(connection);
                        Check(value.Message==expected&&value.Sequence==(ulong)j+1&&value.Generation==connection.Generation&&value.Endpoint.SamePresenceAs(source),"exact receive/order/source");
                        Check(value.Timestamp>=before&&value.Timestamp<=drainStart,"Stopwatch ingress bounds before delayed drain");
                    }
                }
                Check(stable.TryRead()==null&&i.TryRead()==null,"no unsolicited messages");
                p.Send(1,[0xd0,127]);Check(Receive(stable).Message==new MidiMessage(0xd0,127),"unrelated input");
                Report("B1-T3","independent raw-byte peer, two inputs, delayed drain");
                foreach(var bytes in messages)
                {
                    o.Send(MidiMessage.FromBytes(bytes));
                    var got=PeerReceive(p);
                    Check(got.Bytes.SequenceEqual(bytes)&&got.Source==localOut&&got.Dest==p.Address(0),"independent peer exact selected output");
                }
                Check(p.ReadMessage()==null,"no traffic to alternative sink");
                Throws<ArgumentException>(()=>o.Send(default));
                Throws<ArgumentException>(()=>c.OpenOutput(source));
                Throws<OperationCanceledException>(()=>c.OpenInput(source,cancellationToken:new CancellationToken(true)));
                Report("B1-T4","exact independently decoded output and guards");
                // Queue old traffic without consuming topology, then delete and
                // recreate the exact remote numeric port in the same peer client.
                Drain(c);p.Send(0,[0x90,77,1]);p.Delete(0);
                p.Port(0,"replacement",Peer.Both);
                Until(()=>Find(c,p,0,MidiDirection.Input) is {} x&&!x.SamePresenceAs(source),"observe port reuse without topology drain");
                // Refresh settles pending native exit/start notices, but does
                // not consume any of the managed ordered change stream.
                c.Refresh();
                var freshSource=Get(c,p,0,MidiDirection.Input);var freshSink=Get(c,p,0,MidiDirection.Output);
                Check(!freshSink.SamePresenceAs(sink),"output epoch retired");
                var oldData=i.TryRead();var duplicateData=dup.TryRead();
                var inputTerminal=i.Terminal;var duplicateTerminal=dup.Terminal;var outputTerminal=o.Terminal;
                Console.WriteLine($"B1-T5 retirement: input={inputTerminal}; duplicate={duplicateTerminal}; output={outputTerminal}; old data={oldData}; duplicate data={duplicateData}");
                Check(oldData==null&&duplicateData==null,"old queued data fenced");
                Check(inputTerminal?.Reason==TerminalReason.EndpointLost,$"old input terminal: {inputTerminal}");
                Check(duplicateTerminal?.Reason==TerminalReason.EndpointLost,$"duplicate old input terminal: {duplicateTerminal}");
                Check(outputTerminal?.Reason==TerminalReason.EndpointLost,$"old output terminal: {outputTerminal}");
                Throws<MidiTransportException>(()=>o.Send(new(0xc0,42)));
                Throws<MidiTransportException>(()=>c.OpenInput(source));
                Throws<MidiTransportException>(()=>c.OpenOutput(sink));
                Check(p.Route(0,true)<0&&p.Route(0,false)<0,"remote replacement has no old subscriptions");
                p.Send(0,[0x90,55,4]);Check(i.TryRead()==null&&p.ReadMessage()==null,"replacement cannot use old route");
                using(var fresh=c.OpenInput(freshSource))
                using(var output=c.OpenOutput(freshSink))
                {
                    p.Send(0,[0x90,56,4]);Check(Receive(fresh).Message==new MidiMessage(0x90,56,4),"fresh explicit input");
                    output.Send(new(0xc0,42));Check(PeerReceive(p).Bytes.SequenceEqual(new byte[]{0xc0,42}),"fresh explicit output");
                }
                p.Send(1,[0x90,50,5]);Check(Receive(stable).Message==new MidiMessage(0x90,50,5),"unrelated connection survives");
                source=freshSource;sink=freshSink;
                Report("B1-T5","real same remote address reuse; stale guards independent of change consumption");
            }
            Drain(c);
            using(var input=c.OpenInput(source))
            using(var output=c.OpenOutput(otherSink))
            {
                int dest=p.Route(0,true);
                Check(dest>=0,"private receiver route");
                int direct=p.RawSend(1,[0x90,13,1],dest);
                if(direct>=0)
                {
                    Until(()=>input.Terminal!=null,"foreign direct source terminal");
                    Check(input.Terminal?.Reason==TerminalReason.RouteFailure&&input.TryRead()==null,"unexpected source fails closed");
                }
                else Console.WriteLine($"UNEXERCISED foreign direct delivery: kernel rejected {direct}");
                output.Send(new(0xcf,127));Check(PeerReceive(p).Dest==p.Address(1),"unaffected output");
            }
            using(var bad=c.OpenInput(source))
            {
                int rc=p.Malformed(0);
                if(rc>=0)
                {
                    MidiReception? normalized=null;
                    Until(()=>bad.Terminal!=null||(normalized=bad.TryRead()).HasValue,"malformed fixture outcome");
                    if(normalized.HasValue)Console.WriteLine($"UNEXERCISED malformed native event: kernel normalized to {normalized.Value.Message}");
                    else Check(bad.Terminal?.Diagnostic?.Operation=="receive","malformed receive diagnostic");
                }
                else Console.WriteLine($"UNEXERCISED malformed event: kernel rejected {rc}");
            }
            p.Port(8,"exclusive fixture source",Peer.Source);
            p.Port(9,"exclusive fixture sink",Peer.Sink);
            var exclusiveSink=Get(c,p,9,MidiDirection.Output);
            int exclusive=p.Exclusive(8,9,true);
            if(exclusive>=0)
            {
                var failure=Throws<MidiTransportException>(()=>c.OpenOutput(exclusiveSink));
                Check(failure.Diagnostic is { NativeDomain:7, NativeCode:<0 },"actual native exclusive contention diagnostic");
                Console.WriteLine($"exclusive native error: {failure.Diagnostic}");
                Ok(p.Exclusive(8,9,false),"remove exclusive fixture subscription");
            }
            else Console.WriteLine($"UNEXERCISED exclusive setup: {exclusive}");
            using(var unaffected=c.OpenInput(stableSource))
            using(var losing=c.OpenOutput(exclusiveSink))
            {
                p.Delete(9);Until(()=>losing.Terminal!=null,"output remote deletion");
                Throws<MidiTransportException>(()=>losing.Send(new(0xc0,42)));
                p.Send(1,[0xc0,111]);Check(Receive(unaffected).Message==new MidiMessage(0xc0,111),"input survives output failure");
            }
            p.Delete(8);
            Report("B1-T6","private capability, source checks, output failure isolation; see explicit unexercised paths");
            using(var input=c.OpenInput(source))
            using(var stable=c.OpenInput(stableSource))
            {
                for(int j=0;j<1025;j++)
                {
                    ulong activity=c.ActivityVersion;p.Send(0,[0x90,29,1]);
                    Until(()=>c.ActivityVersion!=activity,"capture ingress while consumer paused");
                }
                Until(()=>input.Terminal!=null,"capture ring saturation");
                var first=input.Terminal;Check(first?.Reason==TerminalReason.Overload&&input.TryRead()==null,"overflow first terminal");
                input.Dispose();Check(ReferenceEquals(first,input.Terminal),"cached first terminal");
                p.Send(1,[0xd0,99]);Check(Receive(stable).Message==new MidiMessage(0xd0,99),"unrelated input survives overflow");
            }
            Drain(c);
            // Real observed metadata transitions fill bounded history even
            // without any live route. Require each update at ingress.
            using var historyInput=c.OpenInput(source);
            using var historyOutput=c.OpenOutput(sink);
            p.Send(0,[0x90,39,2]);
            bool invalidated=false;
            for(int j=0;j<270;j++)
            {
                string name=$"history-{j}";p.Change(0,name,Peer.Both);
                Until(()=>!c.GetInventory().IsAuthoritative||Find(c,p,0,MidiDirection.Input)?.Name==name,"observed history update");
                if(!c.GetInventory().IsAuthoritative){invalidated=true;break;}
            }
            Check(invalidated&&c.GetInventory().Diagnostic!=null,"sticky history loss diagnostic");
            Check(historyInput.TryRead()==null&&historyInput.Terminal?.Reason==TerminalReason.HistoryLost&&historyOutput.Terminal?.Reason==TerminalReason.HistoryLost,"history fences both directions and old data before change drain");
            Throws<MidiTransportException>(()=>c.OpenInput(source));
            Throws<MidiTransportException>(()=>historyOutput.Send(new(0xc0,42)));
            Check(c.TryReadChange()?.Kind==TopologyChangeKind.Invalidated,"out of ring invalidation");
            c.Refresh();Check(c.GetInventory().IsAuthoritative,"explicit trustworthy recovery");
            Check(c.TryReadChange()?.Kind==TopologyChangeKind.Recovered,"recovered record");
            var after=Get(c,p,0,MidiDirection.Input);Check(!after.SamePresenceAs(source),"recovery fresh identity");
            source=after;sink=Get(c,p,0,MidiDirection.Output);stableSource=Get(c,p,1,MidiDirection.Input);
            // Repeat with no published live route to demonstrate context
            // diagnostic does not depend on retrieving a connection terminal.
            for(int j=0;j<270&&c.GetInventory().IsAuthoritative;j++)
            {
                string name=$"no-route-history-{j}";p.Change(0,name,Peer.Both);
                Until(()=>!c.GetInventory().IsAuthoritative||Find(c,p,0,MidiDirection.Input)?.Name==name,"no-route history update");
            }
            Check(!c.GetInventory().IsAuthoritative&&c.GetInventory().Diagnostic is { Operation:"observer" },"history diagnostic without routes");
            c.Refresh();Check(c.TryReadChange()?.Kind==TopologyChangeKind.Invalidated&&c.TryReadChange()?.Kind==TopologyChangeKind.Recovered,"sticky loss survives refresh");
            source=Get(c,p,0,MidiDirection.Input);sink=Get(c,p,0,MidiDirection.Output);stableSource=Get(c,p,1,MidiDirection.Input);
            Report("B1-T7","actual capture/history ring overflow, no-route diagnostic and recovery; ALSA FIFO ENOSPC not forced");
            Until(()=>SeqFds()==fdBefore+2,"no live route FIFO before lifecycle suite");int routeFds=SeqFds();
            int reused=0,lastLocal=-1;
            var cycleWatch=Stopwatch.StartNew();
            using(var stable=c.OpenInput(stableSource))
            {
                for(int j=0;j<100;j++)
                {
                    using var input=c.OpenInput(source);using var output=c.OpenOutput(sink);
                    int local=p.Route(0,true);Check(local>=0,"cycle route");
                    if(local==lastLocal)reused++;lastLocal=local;
                    p.Send(0,[0x90,32,(byte)j]);var received=Receive(input);
                    Check(received.Sequence==1&&received.Message.Data2==j,"fresh generation");
                    p.Send(0,[0x90,33,127]); // leave old data queued
                    p.Send(1,[0xc0,(byte)j]);Check(Receive(stable).Message==new MidiMessage(0xc0,(byte)j),"stable unrelated stream");
                    output.Send(new(0xc0,(byte)j));Check(PeerReceive(p).Bytes.SequenceEqual(new byte[]{0xc0,(byte)j}),"cycle output");
                    input.Dispose();output.Dispose();
                    Check(input.TryRead()==null&&input.Terminal?.Reason==TerminalReason.Closed,"old queue fenced");
                }
            }
            Until(()=>p.Route(0,true)<0&&p.Route(0,false)<0&&p.Route(1,true)<0,"native routes reclaimed without topology drain");
            Until(()=>SeqFds()<=routeFds,"native FIFO fds reclaimed");
            Console.WriteLine($"100 cycles/200 opens, elapsed={cycleWatch.Elapsed.TotalMilliseconds:F1}ms, consecutive local address reuse={reused}, seq-fds={SeqFds()}, threads={Threads()}");
            using var proc=Process.GetCurrentProcess();
            var idleCpuBefore=proc.TotalProcessorTime;
            var idleWall=Stopwatch.StartNew();
            using(var cancel=new CancellationTokenSource(TimeSpan.FromMilliseconds(200)))
            {
                Throws<OperationCanceledException>(()=>{while(true)c.WaitForActivity(c.ActivityVersion,cancel.Token);});
            }
            proc.Refresh();
            Console.WriteLine($"Idle activity wait: wall={idleWall.Elapsed.TotalMilliseconds:F1}ms, process CPU={(proc.TotalProcessorTime-idleCpuBefore).TotalMilliseconds:F1}ms");
            Report("B1-T8","100 real cycles, stable input, idle cancellation, fd reclamation");
            Console.WriteLine("Additional controlled barriers and FIFO tests run in separate fault variant; physical and actual UMP-provider tests UNEXERCISED.");
        }
        Until(()=>SeqFds()==fdBefore,"all sequencer descriptors released");
        int threadsAtPreparation=Threads();
        for(int i=0;i<10;i++)Check(MidiContext.TryInitializeProcess(_=>throw new Exception("no-op preparation dispatched")).IsInitialized&&SeqFds()==fdBefore,"no-op preparation");
        Console.WriteLine($"Process preparation: seq-fds={SeqFds()}, process threads before/after={threadsAtPreparation}/{Threads()}");
        using(var last=Context())Check(last.GetInventory().IsAuthoritative,"context recreation");
        Until(()=>SeqFds()==fdBefore,"recreated context released");
        Console.WriteLine($"B1 public production suite completed: {assertions} assertions; seq-fds before/after={fdBefore}/{SeqFds()}; threads before/after={threadsBefore}/{Threads()}");
        return 0;
    }
}
