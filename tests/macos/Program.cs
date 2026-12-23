using System.Diagnostics;
using System.Collections.Concurrent;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Runtime.CompilerServices;
using DQD.MIDI;

internal static class Program
{
    private static readonly TimeSpan Timeout=TimeSpan.FromSeconds(10);
    private static int assertions;
    private static void Check(bool condition,string description)
    {
        Interlocked.Increment(ref assertions);
        if(!condition)throw new Exception("Assertion failed: "+description);
    }
    private static void Until(Func<bool> condition,string description)
    {
        var limit=Stopwatch.StartNew();
        while(!condition()){
            if(limit.Elapsed>Timeout)throw new TimeoutException(description);
            Thread.Sleep(1);
        }
    }
    private static T Throws<T>(Action action) where T:Exception
    {
        try{action();}catch(T e){Check(true,typeof(T).Name);return e;}
        throw new Exception("Expected "+typeof(T).Name);
    }
    private static MidiContext Context()
    {
        var availability=MidiContext.TryCreate();
        return availability.Context??throw new Exception($"Native context unavailable: {availability.Error?.Failure} {availability.Error?.Diagnostic}");
    }
    private sealed class Peer:IDisposable
    {
        private readonly Process process;
        public Peer(string path)
        {
            process=Process.Start(new ProcessStartInfo(path){RedirectStandardInput=true,RedirectStandardOutput=true,UseShellExecute=false})
                ??throw new Exception("Unable to start independent MIDI peer.");
            Check(Read()=="READY","independent peer ready");
        }
        private string Read()=>process.StandardOutput.ReadLineAsync().WaitAsync(Timeout).GetAwaiter().GetResult()
            ??throw new Exception("Peer exited without a reply.");
        public string[] Command(string command,bool allowUnavailable=false)
        {
            process.StandardInput.WriteLine(command);process.StandardInput.Flush();
            var result=Read();Console.WriteLine($"PEER {command.Split(' ')[0]} {result[..Math.Min(200,result.Length)]}");
            if(allowUnavailable&&result.StartsWith("UNAVAILABLE",StringComparison.Ordinal))return result.Split(' ');
            Check(result=="OK"||result.StartsWith("OK ",StringComparison.Ordinal),"native fixture status: "+result);
            return result.Split(' ');
        }
        public (uint Source,uint Dest,int SourceUid,int DestUid) Add(int slot,bool restore=false)
        {
            var p=Command($"{(restore?"restore":"add")} {slot}");
            return (uint.Parse(p[1]),uint.Parse(p[2]),int.Parse(p[3]),int.Parse(p[4]));
        }
        public void Emit(int slot,params uint[] words)=>Command($"emit {slot} "+string.Join(" ",words.Select(x=>x.ToString("X8"))));
        public List<(int Sink,uint Word)> Drain()
        {
            var p=Command("recv");int count=int.Parse(p[1]);Check(p.Length==2+2*count,"complete peer oracle trace");
            var result=new List<(int,uint)>();
            for(int i=0;i<count;++i)result.Add((int.Parse(p[2+2*i]),uint.Parse(p[3+2*i],NumberStyles.HexNumber)));
            return result;
        }
        public void Dispose()
        {
            if(!process.HasExited){
                process.StandardInput.WriteLine("quit");process.StandardInput.Flush();
                if(!process.WaitForExit((int)Timeout.TotalMilliseconds)){process.Kill();process.WaitForExit();throw new TimeoutException("Peer cleanup");}
            }
            Check(process.ExitCode==0,"independent peer exited cleanly");process.Dispose();
        }
    }
    private static MidiEndpoint? Find(MidiContext context,MidiDirection direction,uint exactRef)
    {
        var inventory=context.GetInventory();
        if(!inventory.IsAuthoritative)return null;
        var prefix=$"CoreMIDI {(direction==MidiDirection.Input?"source":"destination")} ref={exactRef} ";
        return inventory.Endpoints.SingleOrDefault(e=>e.Direction==direction&&e.Detail.StartsWith(prefix,StringComparison.Ordinal));
    }
    private static MidiEndpoint Get(MidiContext c,MidiDirection direction,uint exactRef)
    {
        MidiEndpoint? result=null;
        try{Until(()=>(result=Find(c,direction,exactRef))!=null,$"exact fixture {direction}/{exactRef}");}
        catch(TimeoutException){
            var inventory=c.GetInventory();
            Console.WriteLine($"TIMEOUT inventory authoritative={inventory.IsAuthoritative} revision={inventory.Revision} diagnostic={inventory.Diagnostic}");
            foreach(var endpoint in inventory.Endpoints)Console.WriteLine($"  {endpoint.Direction} {endpoint.Name} {endpoint.Detail}");
            while(c.TryReadChange() is {} change)Console.WriteLine($"  CHANGE {change.Revision} {change.Kind} {change.Reason} {change.Endpoint?.Detail}");
            throw;
        }
        return result!;
    }
    private static void Removed(MidiContext c,uint source,uint destination)
    {
        try{Until(()=>{
            var snapshot=c.GetInventory();
            return snapshot.IsAuthoritative&&!snapshot.Endpoints.Any(e=>
                e.Direction==MidiDirection.Input&&e.Detail.StartsWith($"CoreMIDI source ref={source} ",StringComparison.Ordinal)||
                e.Direction==MidiDirection.Output&&e.Detail.StartsWith($"CoreMIDI destination ref={destination} ",StringComparison.Ordinal));
        },"authoritative source/destination removal");}
        catch(TimeoutException){
            var inventory=c.GetInventory();
            Console.WriteLine($"REMOVAL TIMEOUT source={source} destination={destination} authoritative={inventory.IsAuthoritative} revision={inventory.Revision} diagnostic={inventory.Diagnostic}");
            foreach(var endpoint in inventory.Endpoints)Console.WriteLine($"  {endpoint.Direction} {endpoint.Name} {endpoint.Detail}");
            while(c.TryReadChange() is {} change)Console.WriteLine($"  CHANGE {change.Revision} {change.Kind} {change.Reason} {change.Endpoint?.Detail}");
            throw;
        }
    }
    private static MidiReception Read(MidiConnection r)
    {
        MidiReception? message=null;
        Until(()=>{message=r.TryRead();return message!=null||r.Terminal!=null;},"native reception");
        return message??throw new Exception("Route retired: "+r.Terminal);
    }
    private static uint Word(int group,byte[] b)=>0x20000000u|((uint)group<<24)|((uint)b[0]<<16)|((uint)b[1]<<8)|(b.Length==3?b[2]:0u);
    private static void DrainChanges(MidiContext c){while(c.TryReadChange()!=null){}}
    private static void MainSuite(Peer peer)
    {
        using var c=Context();using var independent=Context();
        Check(c.GetInventory().IsAuthoritative&&independent.GetInventory().IsAuthoritative,"initial authoritative inventories");
        var a=peer.Add(0);
        var source=Get(c,MidiDirection.Input,a.Source);var dest=Get(c,MidiDirection.Output,a.Dest);
        OnMain(()=>{
            using var ui=Context();ui.Refresh();
            var endpoint=Find(ui,MidiDirection.Output,a.Dest);
            Check(endpoint!=null,"main-thread synchronous refreshed exact endpoint");
            using var output=ui.OpenOutput(endpoint!,0);
            Check(output.Terminal==null,"main-thread synchronous open and disposal");
        });
        var b=peer.Add(1);var otherSource=Get(c,MidiDirection.Input,b.Source);var otherDest=Get(c,MidiDirection.Output,b.Dest);
        Check(source.Name==otherSource.Name&&source.Detail!=otherSource.Detail&&!source.SamePresenceAs(otherSource),"duplicate Unicode names, distinct refs");
        Check(!Get(independent,MidiDirection.Input,a.Source).SamePresenceAs(source),"independent context identity");
        Throws<ArgumentException>(()=>independent.OpenInput(source));
        Check(source.AddressableGroups==65535&&source.GetGroupSupport(3)==GroupSupport.Unknown,"plain protocol-1 group capability unknown");
        DrainChanges(c);
        using var g0=c.OpenInput(source,0);using var g3=c.OpenInput(source,3);using var g15=c.OpenInput(source,15);
        using var duplicate=independent.OpenInput(Get(independent,MidiDirection.Input,a.Source),3);
        using var alternate=c.OpenInput(otherSource,3);
        using var o0=c.OpenOutput(dest,0);using var o3=c.OpenOutput(dest,3);using var o15=c.OpenOutput(dest,15);
        byte[][] messages=[[0x80,0,127],[0x9f,127,0],[0xa0,12,64],[0xbf,127,0],[0xc0,0],[0xcf,127],[0xd0,127],[0xef,1,64],[0xe0,127,127],[0x90,60,1],[0x90,60,1]];
        var before=Stopwatch.GetTimestamp();
        peer.Emit(0,messages.Select(b=>Word(3,b)).ToArray());
#if PACKAGE_CONSUMER
        Thread.Sleep(150);
        long delayedRead = Stopwatch.GetTimestamp();
#endif
        ulong sequence=0;
        foreach(var bytes in messages){
            var received=Read(g3);var copy=Read(duplicate);
            Check(received.Message==MidiMessage.FromBytes(bytes)&&copy.Message==received.Message,"exact input bytes");
            Check(received.Sequence==++sequence&&received.Group==3&&received.Generation==g3.Generation,"group, sequence, generation");
            Check(received.Timestamp>=before&&received.Timestamp<=Stopwatch.GetTimestamp(),"native ingress Stopwatch bounds");
#if PACKAGE_CONSUMER
            Check(received.Timestamp < delayedRead, "timestamp captured before delayed consumer drain");
#endif
        }
        peer.Emit(0,Word(0,messages[0]),Word(15,messages[1]));
        Check(Read(g0).Message==MidiMessage.FromBytes(messages[0])&&Read(g15).Message==MidiMessage.FromBytes(messages[1]),"distinct nonzero/zero groups");
        Check(g3.TryRead()==null&&alternate.TryRead()==null,"foreign source/group not merged");
        foreach(var message in messages){
            var m=MidiMessage.FromBytes(message);o0.Send(m);o3.Send(m);o15.Send(m);
        }
        var sent=new List<(int Sink,uint Word)>();
        Until(()=>{sent.AddRange(peer.Drain());return sent.Count>=messages.Length*3;},"independent sink trace");
        // Each connection owns its order; independent native ports need
        // not interleave in the order in which the caller invoked Send.
        Check(sent.Count==messages.Length*3&&sent.All(x=>x.Sink==0),"actual exact send count and sink selection");
        foreach(int group in new[]{0,3,15})
            Check(sent.Where(x=>((x.Word>>24)&15)==group).Select(x=>x.Word).SequenceEqual(messages.Select(m=>Word(group,m))),"actual exact send words per group");
        Check(peer.Drain().Count==0,"no unsolicited traffic");
        Console.WriteLine("B3-T4/T5: actual native group 0/3/15 input and output values/timing");
        peer.Command("rename 0");
        MidiEndpoint? renamed=null;
        Until(()=>{renamed=Find(c,MidiDirection.Input,a.Source);return renamed?.Name.Contains("更新",StringComparison.Ordinal)==true;},"actual Unicode rename");
        Check(renamed!.SamePresenceAs(source)&&g3.Terminal==null,"metadata-only continuity");
        peer.Command("drop 0");
        Until(()=>g3.Terminal!=null&&o3.Terminal!=null,"remove retires active input/output without managed topology drain");
        Check(g3.Terminal?.Reason==TerminalReason.EndpointLost&&o3.Terminal?.Reason==TerminalReason.EndpointLost,"exact removal terminal cause");
        Check(g3.TryRead()==null&&alternate.Terminal==null,"retired queue suppressed, unrelated source survives");
        Throws<MidiTransportException>(()=>o3.Send(new(0xc0,1)));
        Until(()=>c.GetInventory().IsAuthoritative&&Find(c,MidiDirection.Input,a.Source)==null,"authoritative exact removal inventory");
        Check(Throws<MidiTransportException>(()=>c.OpenInput(source,3)).Failure==MidiFailure.Stale,"stale selection rejected");
        var replacement=peer.Add(0,true);
        Check(replacement.SourceUid==a.SourceUid&&replacement.DestUid==a.DestUid,"same UID fixture restoration");
        var fresh=Get(c,MidiDirection.Input,replacement.Source);
        Check(!fresh.SamePresenceAs(source),"replacement fresh observation");
        if(replacement.Source==a.Source||replacement.Dest==a.Dest)
            Console.WriteLine("OBSERVED actual ref reuse; inspect native retarget characterization separately");
        DrainChanges(c);DrainChanges(independent);
#if PACKAGE_CONSUMER
        using var resourceProcess = Process.GetCurrentProcess();
        var trafficCpu = resourceProcess.TotalProcessorTime;
        var trafficWall = Stopwatch.StartNew();
#endif
        for(int i=0;i<100;++i){
            using var input=c.OpenInput(fresh,3);
            using var output=c.OpenOutput(Get(c,MidiDirection.Output,replacement.Dest),3);
            peer.Emit(0,Word(3,messages[3]));
            Check(Read(input).Message==MidiMessage.FromBytes(messages[3]),"cycle input");
            output.Send(new(0xc0,(byte)(i%128)));
            input.Dispose();Check(input.TryRead()==null&&input.Terminal?.Reason==TerminalReason.Closed,"cycle retired data");
            output.Dispose();
        }
        Console.WriteLine("B3-T7: 100 actual close/reopen cycles, 200 opens");
#if PACKAGE_CONSUMER
        Console.WriteLine($"Packaged traffic cycles: wall={trafficWall.Elapsed.TotalMilliseconds:F1}ms CPU={(resourceProcess.TotalProcessorTime-trafficCpu).TotalMilliseconds:F1}ms");
#endif
        using var overloaded=c.OpenInput(fresh,3);
        var burst=string.Join(" ",Enumerable.Repeat(Word(3,messages[0]).ToString("X8"),32));
        peer.Command("burst 0 48 "+burst);
        Until(()=>overloaded.Terminal!=null,"actual capture overload");
        Check(overloaded.Terminal?.Reason==TerminalReason.Overload&&overloaded.TryRead()==null&&alternate.Terminal==null,"overload isolation and terminal");
        peer.Command("drop 0");Removed(c,replacement.Source,replacement.Dest);Removed(independent,replacement.Source,replacement.Dest);
        peer.Command("drop 1");Removed(c,b.Source,b.Dest);Removed(independent,b.Source,b.Dest);
        Console.WriteLine("B3-T6/T8: removal/replacement, actual capture overload");
#if PACKAGE_CONSUMER
        DrainChanges(c);
        using var idle = new CancellationTokenSource(TimeSpan.FromSeconds(1));
        var idleCpu = resourceProcess.TotalProcessorTime;
        var idleWall = Stopwatch.StartNew();
        int wakes = 0;
        try {
            while(!idle.IsCancellationRequested) {
                var observed = c.ActivityVersion;
                DrainChanges(c);
                c.WaitForActivity(observed,idle.Token);
                wakes++;
            }
        } catch(OperationCanceledException) when(idle.IsCancellationRequested) {}
        Console.WriteLine($"Packaged idle: wall={idleWall.Elapsed.TotalMilliseconds:F1}ms CPU={(resourceProcess.TotalProcessorTime-idleCpu).TotalMilliseconds:F1}ms completed waits={wakes}");
#endif
        _=otherDest;
    }
    private static void OfflineSuite(Peer peer)
    {
        using var c=Context();
        var a=peer.Add(0);var b=peer.Add(1);
        var source=Get(c,MidiDirection.Input,a.Source);
        using var old=c.OpenInput(source,3);
        using var unaffected=c.OpenInput(Get(c,MidiDirection.Input,b.Source),3);
        peer.Emit(0,0x23903c01);
        // No managed topology drain across the rapid property-only cycle.
        peer.Command("offline 0");peer.Command("online 0");
        Until(()=>old.Terminal!=null,"rapid offline/online fences old native generation");
        Check(old.Terminal?.Reason==TerminalReason.EndpointLost&&old.TryRead()==null,"old data and observed incarnation retired");
        MidiEndpoint? fresh=null;
        Until(()=>{fresh=Find(c,MidiDirection.Input,a.Source);return fresh!=null&&!fresh.SamePresenceAs(source);},"fresh online observation on exact ref");
        Check(unaffected.Terminal==null,"unrelated source survived property change");
        Check(Throws<MidiTransportException>(()=>c.OpenInput(source,3)).Failure==MidiFailure.Stale,"old property-loss selection rejected");
        using var recovered=c.OpenInput(fresh!,3);
        peer.Emit(0,0x23c00700);
        Check(Read(recovered).Message==new MidiMessage(0xc0,7),"fresh online route input");
        peer.Command("drop 0");Removed(c,a.Source,a.Dest);
        peer.Command("drop 1");Removed(c,b.Source,b.Dest);
        Console.WriteLine("B3-T2/T6: actual rapid virtual endpoint offline/online without managed topology drain");
    }
    private static void HistorySuite(Peer peer)
    {
        for(int cycle=0;cycle<12;cycle++){
            using var a=Context();using var b=Context();
            var pair=peer.Add(0);
            using var input=a.OpenInput(Get(a,MidiDirection.Input,pair.Source),3);
            using var output=b.OpenOutput(Get(b,MidiDirection.Output,pair.Dest),3);
            _=Get(a,MidiDirection.Output,pair.Dest);_=Get(b,MidiDirection.Input,pair.Source);
            peer.Command("drop 0");
            Removed(a,pair.Source,pair.Dest);Removed(b,pair.Source,pair.Dest);
            Check(input.Terminal?.Reason==TerminalReason.EndpointLost&&output.Terminal?.Reason==TerminalReason.EndpointLost,$"history cycle {cycle}");
            Console.WriteLine($"history cycle {cycle+1}/12 exact authoritative removal");
        }
    }
    private static void OwnershipSuite(Peer peer)
    {
        using var survivor=Context();
        var pair=peer.Add(0);
        using var independent=survivor.OpenInput(Get(survivor,MidiDirection.Input,pair.Source),3);
        for(int cycle=0;cycle<12;cycle++){
            using var c=Context();
            var source=Get(c,MidiDirection.Input,pair.Source);
            var dest=Get(c,MidiDirection.Output,pair.Dest);
            var input=c.OpenInput(source,3);
            var output=c.OpenOutput(dest,3);
            using var start=new Barrier(3);
            using var stop=new CancellationTokenSource();
            var reader=Task.Run(()=>{
                start.SignalAndWait(Timeout);
                while(!stop.IsCancellationRequested){
                    var value=input.TryRead();
                    if(value is {} got)Check(got.Generation==input.Generation,"concurrent read generation");
                    if(input.Terminal!=null)break;
                    Thread.Yield();
                }
            });
            var sender=Task.Run(()=>{
                start.SignalAndWait(Timeout);
                for(int i=0;i<64&&!stop.IsCancellationRequested;i++){
                    try{output.Send(new(0xc0,42));}
                    catch(MidiTransportException e) when(e.Failure==MidiFailure.Closed){break;}
                    Thread.Yield();
                }
            });
            Check(start.SignalAndWait(Timeout),"concurrent read/send/close barrier");
            peer.Emit(0,Word(3,[0x90,60,1]));
            // Dispose overlaps ongoing reader/sender/provider delivery. The
            // independent same-source generation remains valid throughout.
            if(cycle%2==0){
                input.Dispose();output.Dispose();c.Dispose();
            }else c.Dispose();
            stop.Cancel();
            Check(Task.WaitAll(new[]{reader,sender},Timeout),"read/send finished after actual disposal");
            Check(input.TryRead()==null&&input.Terminal?.Reason is TerminalReason.Closed or TerminalReason.ContextDisposed,"old input terminal after disposal");
            Check(output.Terminal?.Reason is TerminalReason.Closed or TerminalReason.ContextDisposed,"old output terminal after disposal");
            Throws<MidiTransportException>(()=>output.Send(new(0xc0,42)));
            Check(independent.Terminal==null&&Read(independent).Message==new MidiMessage(0x90,60,1),"independent generation survived concurrent disposal");
            _=peer.Drain();
            using var canceled=new CancellationTokenSource();canceled.Cancel();
            using var fresh=Context();
            var selected=Get(fresh,MidiDirection.Input,pair.Source);
            Throws<OperationCanceledException>(()=>fresh.OpenInput(selected,3,canceled.Token));
            using var postCancel=fresh.OpenInput(selected,3);
            Check(postCancel.Terminal==null,"canceled open leaves no resource reservation");
        }
        peer.Command("drop 0");Removed(survivor,pair.Source,pair.Dest);
        Console.WriteLine("B3-T6/T7 actual read/send/close/context-disposal overlap and canceled opens");
    }
    private static void MetadataSuite(Peer peer)
    {
        if(!OperatingSystem.IsMacOSVersionAtLeast(15)){
            Console.WriteLine("B3-T3 optional manager absent on older runtime; actual discovery not exercised.");return;
        }
        using var c=Context();
        var result=peer.Command("metadata",allowUnavailable:true);
        if(result[0]=="UNAVAILABLE"){
            throw new Exception("B3-T3 actual mutable fixture UNAVAILABLE: "+string.Join(" ",result));
        }
        uint source=uint.Parse(result[1]),dest=uint.Parse(result[2]);
        var initialInput=Get(c,MidiDirection.Input,source);
        var initialOutput=Get(c,MidiDirection.Output,dest);
        Console.WriteLine($"Metadata initial support: input 5={initialInput.GetGroupSupport(5)} output 3={initialOutput.GetGroupSupport(3)}");
        MidiEndpoint? input=null,output=null;
        bool Known(){
            input=Find(c,MidiDirection.Input,source);output=Find(c,MidiDirection.Output,dest);
            return input?.GetGroupSupport(5)==GroupSupport.Supported&&output?.GetGroupSupport(3)==GroupSupport.Supported;
        }
        var initialWait=Stopwatch.StartNew();
        while(!Known()&&initialWait.Elapsed<TimeSpan.FromSeconds(1))Thread.Sleep(1);
        if(!Known()){
            Console.WriteLine("Actual cache did not advertise both directional ranges; testing explicit post-registration Function Block reconfiguration.");
            peer.Command("configure-meta-away");
            // Ensure the producer's main loop services the intermediate state.
            Thread.Sleep(200);
            peer.Command("configure-meta");
        }
        var known=true;
        try{Until(Known,"real directional UMP function blocks");}
        catch(TimeoutException){
            var inventory=c.GetInventory();
            Console.WriteLine($"Actual cache after reconfiguration: authoritative={inventory.IsAuthoritative} input5={input?.GetGroupSupport(5)} output3={output?.GetGroupSupport(3)} diagnostic={inventory.Diagnostic}");
            // An unavailable known direction is still a failure of that
            // qualification, but exercise actual unknown-direction history
            // independently rather than stopping before all transitions.
            if(input?.GetGroupSupport(5)!=GroupSupport.Unknown||output?.GetGroupSupport(3)!=GroupSupport.Unknown||!inventory.IsAuthoritative)throw;
            known=false;
            Console.WriteLine("B3-T3 known-direction discovery FAILED; continuing actual Unknown-direction notification/history characterization.");
        }
        Check(input!.GetGroupSupport(3)==GroupSupport.Unknown&&output!.GetGroupSupport(5)==GroupSupport.Unknown,"no invented opposite-direction knowledge");
        using var route=c.OpenOutput(output!,3);
        var other=peer.Add(0);
        using var unrelated=c.OpenOutput(Get(c,MidiDirection.Output,other.Dest),3);
        DrainChanges(c);
        // Deliberately hold actual main temporarily while the independent
        // peer changes metadata. On a provider that posts on another thread,
        // the ingress barrier must be visible without pumping or deadlock.
        OnMain(()=>{
            peer.Command("disable-meta");
            var until=Stopwatch.StartNew();
            bool pending=false;
            while(until.Elapsed<TimeSpan.FromMilliseconds(750)){
                var snapshot=c.GetInventory();
                if(!snapshot.IsAuthoritative&&snapshot.Diagnostic?.Message.Contains("metadata reconciliation pending",StringComparison.Ordinal)==true){
                    pending=true;break;
                }
                Thread.Sleep(1);
            }
            if(pending){
                Check(!c.GetInventory().IsAuthoritative,"off-main metadata pending without a nested pump");
                Throws<MidiTransportException>(()=>route.Send(new(0xc0,42)));
                Throws<MidiTransportException>(()=>c.OpenOutput(output!,3));
                // Main-thread Refresh/Create may now explicitly service the
                // native inbox inline. The worker-side pending barrier is
                // qualified separately in the controlled tests.
                Console.WriteLine("B3-T3/T9 actual off-main notification barrier while OS main paused");
            }else Console.WriteLine("Provider did not deliver a pending metadata notice within paused-main interval; controlled ingress test covers this boundary.");
        });
        Until(()=>route.Terminal!=null&&Find(c,MidiDirection.Output,dest)?.GetGroupSupport(3)==
            (known?GroupSupport.Unsupported:GroupSupport.Unknown),"metadata disable ingress");
        Check(route.Terminal?.Reason==TerminalReason.GroupLost,"group loss terminal before topology drain");
        Throws<MidiTransportException>(()=>route.Send(new(0xc0,42)));
        Check(unrelated.Terminal==null,"unrelated endpoint survives group loss");
        var disabled=Get(c,MidiDirection.Output,dest);
        if(known)Throws<MidiTransportException>(()=>c.OpenOutput(disabled,3));
        // Unknown remains addressable, even when the provider locally
        // disables a block whose direction the real cache never confirms.
        using var disabledRoute=known?null:c.OpenOutput(disabled,3);
        peer.Command("enable-meta");
        Until(()=>Find(c,MidiDirection.Output,dest)?.GetGroupSupport(3)==
            (known?GroupSupport.Supported:GroupSupport.Unknown)&&
            (known||disabledRoute!.Terminal!=null),"metadata reenable");
        if(!known)Check(disabledRoute!.Terminal?.Reason==TerminalReason.GroupLost,"restoration notification retires unknown group epoch");
        Throws<MidiTransportException>(()=>c.OpenOutput(output!,3));
        Throws<MidiTransportException>(()=>c.OpenOutput(disabled,3));
        using var recovered=c.OpenOutput(Get(c,MidiDirection.Output,dest),3);
        peer.Command("drop-meta");
        Removed(c,source,dest);
        Check(unrelated.Terminal==null,"unrelated endpoint survives metadata removal");
        peer.Command("drop 0");Removed(c,other.Source,other.Dest);
        if(!known){
            Console.WriteLine("B3-T3 actual Unknown-direction disable/restore and history PASS; known-direction qualification still FAILED");
            throw new Exception("B3-T3 real directional UMP function-block support unavailable in this provider");
        }
        Console.WriteLine("B3-T3: actual directional discovered metadata and disable/restore");
    }
    private static void MetadataStaticSuite(Peer peer)
    {
        if(!OperatingSystem.IsMacOSVersionAtLeast(15))return;
        using var c=Context();
        var p=peer.Command("metadata-static",allowUnavailable:true);
        if(p[0]=="UNAVAILABLE")throw new Exception("Static metadata provider unavailable: "+string.Join(" ",p));
        uint source=uint.Parse(p[1]),dest=uint.Parse(p[2]);
        var input=Get(c,MidiDirection.Input,source);var output=Get(c,MidiDirection.Output,dest);
        Console.WriteLine($"Static initial: input3={input.GetGroupSupport(3)} output3={output.GetGroupSupport(3)}");
        bool Known(){
            input=Find(c,MidiDirection.Input,source)!;output=Find(c,MidiDirection.Output,dest)!;
            return input?.GetGroupSupport(3)==GroupSupport.Supported&&output?.GetGroupSupport(3)==GroupSupport.Supported;
        }
        try{Until(Known,"actual static bidirectional group 3");}
        catch(TimeoutException){
            Console.WriteLine($"Static group support unavailable: input3={input?.GetGroupSupport(3)} output3={output?.GetGroupSupport(3)} diagnostic={c.GetInventory().Diagnostic}");
            throw;
        }
        Check(input!.GetGroupSupport(5)==GroupSupport.Unknown&&output!.GetGroupSupport(5)==GroupSupport.Unknown,"static subset leaves complement unknown");
        using var readRoute=c.OpenInput(input,3);using var writeRoute=c.OpenOutput(output,3);
        var other=peer.Add(0);using var unrelated=c.OpenOutput(Get(c,MidiDirection.Output,other.Dest),3);
        DrainChanges(c);peer.Command("drop-meta");Removed(c,source,dest);
        Check(readRoute.Terminal!=null&&writeRoute.Terminal!=null&&unrelated.Terminal==null,"actual static endpoint removal fences both routes, not sibling");
        Throws<MidiTransportException>(()=>c.OpenInput(input,3));Throws<MidiTransportException>(()=>c.OpenOutput(output,3));
        p=peer.Command("restore-meta-endpoint");source=uint.Parse(p[1]);dest=uint.Parse(p[2]);
        Until(Known,"restored actual static bidirectional group");
        using var fresh=c.OpenOutput(output!,3);
        peer.Command("drop-meta");Removed(c,source,dest);
        Check(fresh.Terminal!=null&&unrelated.Terminal==null,"restored static route retired independently");
        peer.Command("drop 0");Removed(c,other.Source,other.Dest);
        Console.WriteLine("B3-T3 actual static bidirectional metadata, partial subset and endpoint restore PASS; not dynamic directional disable/restore");
    }
    private static void MetadataDiscoverySuite(Peer peer)
    {
        if(!OperatingSystem.IsMacOSVersionAtLeast(15))return;
        using var c=Context();
        var p=peer.Command("metadata",allowUnavailable:true);
        if(p[0]=="UNAVAILABLE")throw new Exception("Metadata fixture unavailable: "+string.Join(" ",p));
        uint source=uint.Parse(p[1]),dest=uint.Parse(p[2]);
        var input=Get(c,MidiDirection.Input,source);var output=Get(c,MidiDirection.Output,dest);
        bool Known()=>Find(c,MidiDirection.Input,source)?.GetGroupSupport(5)==GroupSupport.Supported&&
            Find(c,MidiDirection.Output,dest)?.GetGroupSupport(3)==GroupSupport.Supported;
        if(OperatingSystem.IsMacOSVersionAtLeast(26))Until(Known,"real directional group disclosure on qualified provider");
        else {
            var delay=Stopwatch.StartNew();
            while(!Known()&&delay.Elapsed<TimeSpan.FromSeconds(1))Thread.Sleep(1);
        }
        input=Get(c,MidiDirection.Input,source);output=Get(c,MidiDirection.Output,dest);
        var a=input.GetGroupSupport(5);var b=output.GetGroupSupport(3);
        Check((a is GroupSupport.Unknown or GroupSupport.Supported)&&(b is GroupSupport.Unknown or GroupSupport.Supported),
            "truthful actual directional group knowledge");
        Check(input.GetGroupSupport(3)==GroupSupport.Unknown&&output.GetGroupSupport(5)==GroupSupport.Unknown,"no invented opposite-direction knowledge");
        using var read=c.OpenInput(input,5);using var write=c.OpenOutput(output,3);
        Check(read.Terminal==null&&write.Terminal==null,"actual directional selection remains addressable");
        Console.WriteLine($"B3-T3 actual directional disclosure: input5={a} output3={b}; no mutation attempted");
        // Explicit UI-side reread of the Apple cache, not a promise to force
        // the system/provider to publish new data. No nested pump.
        OnMain(()=>c.Refresh());
        Check(c.GetInventory().IsAuthoritative&&read.Terminal==null&&write.Terminal==null,"stable metadata refresh preserves selections");
    }
    // The raw Apple-only observer established that an endpoint cache disable
    // publishes an endpoint-update (not a removal) even when its cached groups
    // and refs remain unchanged. Exercise that actual notification separately
    // from strict mutable Function Block/endpoint-removal qualification.
    private static void MetadataNoticeSuite(Peer peer)
    {
        if(!OperatingSystem.IsMacOSVersionAtLeast(15))return;
        using var c=Context();
        var p=peer.Command("metadata-static",allowUnavailable:true);
        if(p[0]=="UNAVAILABLE")throw new Exception("Static metadata provider unavailable: "+string.Join(" ",p));
        uint source=uint.Parse(p[1]),dest=uint.Parse(p[2]);
        var input=Get(c,MidiDirection.Input,source);var output=Get(c,MidiDirection.Output,dest);
        // On an older provider, wait briefly for asynchronous metadata
        // convergence; on 26.x demand the proven positive cache behavior.
        if(OperatingSystem.IsMacOSVersionAtLeast(26))
            Until(()=>Find(c,MidiDirection.Input,source)?.GetGroupSupport(3)==GroupSupport.Supported&&
                Find(c,MidiDirection.Output,dest)?.GetGroupSupport(3)==GroupSupport.Supported,"actual static bidirectional support");
        else {
            var delay=Stopwatch.StartNew();
            while(delay.Elapsed<TimeSpan.FromSeconds(1)&&
                (Find(c,MidiDirection.Input,source)?.GetGroupSupport(3)!=GroupSupport.Supported||
                 Find(c,MidiDirection.Output,dest)?.GetGroupSupport(3)!=GroupSupport.Supported))Thread.Sleep(1);
        }
        input=Get(c,MidiDirection.Input,source);output=Get(c,MidiDirection.Output,dest);
        var expected=input.GetGroupSupport(3);
        Check((expected is GroupSupport.Unknown or GroupSupport.Supported)&&output.GetGroupSupport(3)==expected,
            "consistent observed static direction knowledge");
        Check(input.GetGroupSupport(5)==GroupSupport.Unknown&&output.GetGroupSupport(5)==GroupSupport.Unknown,"static complement stays unknown");
        using var read=c.OpenInput(input,3);using var write=c.OpenOutput(output,3);
        var other=peer.Add(0);using var unrelated=c.OpenOutput(Get(c,MidiDirection.Output,other.Dest),3);
        DrainChanges(c);
        Check(read.Terminal==null&&write.Terminal==null&&unrelated.Terminal==null,"routes live before actual notice");
        peer.Command("drop-meta");
        Until(()=>read.Terminal!=null&&write.Terminal!=null&&c.GetInventory().IsAuthoritative,"actual endpoint metadata notice fences both routes");
        // A future provider may deliver a real removal rather than the
        // observed equal-mask update. Neither permits the stale selections.
        Check(read.Terminal!.Reason==TerminalReason.GroupLost||Find(c,MidiDirection.Input,source)==null,"input group epoch fenced or endpoint removed");
        Check(write.Terminal!.Reason==TerminalReason.GroupLost||Find(c,MidiDirection.Output,dest)==null,"output group epoch fenced or endpoint removed");
        Check(unrelated.Terminal==null,"unrelated endpoint survives metadata notice");
        Throws<MidiTransportException>(()=>write.Send(new(0xc0,42)));
        Throws<MidiTransportException>(()=>c.OpenInput(input,3));Throws<MidiTransportException>(()=>c.OpenOutput(output,3));
        Console.WriteLine($"B3-T3 actual endpoint notification retirement: input={read.Terminal!.Reason} output={write.Terminal!.Reason} initialSupport={expected}");
        DrainChanges(c);
        p=peer.Command("restore-meta-endpoint");
        source=uint.Parse(p[1]);dest=uint.Parse(p[2]);
        bool sourceRestored=false,destRestored=false;
        Until(()=>{
            while(c.TryReadChange() is {} change){
                if(change.Kind!=TopologyChangeKind.Upsert||change.Endpoint is not {} e)continue;
                sourceRestored|=e.Direction==MidiDirection.Input&&e.Detail.StartsWith($"CoreMIDI source ref={source} ",StringComparison.Ordinal);
                destRestored|=e.Direction==MidiDirection.Output&&e.Detail.StartsWith($"CoreMIDI destination ref={dest} ",StringComparison.Ordinal);
            }
            return sourceRestored&&destRestored&&Find(c,MidiDirection.Input,source)?.GetGroupSupport(3)==expected&&
                Find(c,MidiDirection.Output,dest)?.GetGroupSupport(3)==expected;
        },"actual static observed restore with new exact upserts");
        Throws<MidiTransportException>(()=>c.OpenOutput(output,3));
        using var freshRead=c.OpenInput(Get(c,MidiDirection.Input,source),3);
        using var freshWrite=c.OpenOutput(Get(c,MidiDirection.Output,dest),3);
        Check(freshRead.Terminal==null&&freshWrite.Terminal==null,"fresh selections after actual endpoint notification");
        Check(unrelated.Terminal==null,"unrelated route survives restore");
        OnMain(()=>c.Refresh());
        Check(c.GetInventory().IsAuthoritative&&freshRead.Terminal==null&&freshWrite.Terminal==null&&unrelated.Terminal==null,
            "explicit main refresh after actual notice preserves stable selections");
        peer.Command("drop-meta");
        Until(()=>freshRead.Terminal!=null&&freshWrite.Terminal!=null,"second actual endpoint metadata notice");
        Check(unrelated.Terminal==null,"unrelated route survives second metadata notice");
        peer.Command("drop 0");Removed(c,other.Source,other.Dest);
        Console.WriteLine("B3-T3 actual endpoint notification/history PASS (not a dynamic Function Block state change or proof of endpoint removal)");
    }
    // Test host only: serve the actual native main loop, never pump inside
    // ordinary transport calls. The dispatcher only enqueues a managed action.
    [DllImport("/usr/lib/libSystem.B.dylib")]
    private static extern int pthread_main_np();
    [DllImport("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")]
    private static extern int CFRunLoopRunInMode(nint mode,double seconds,byte returnAfterSourceHandled);
    private static readonly ConcurrentQueue<Action> MainActions=new();
    private static nint mainMode;
    private static void Post(Action action)=>MainActions.Enqueue(action);
    private static void Pump()
    {
        if(pthread_main_np()==0)throw new Exception("Not actual native main loop");
        while(MainActions.TryDequeue(out var action))action();
        _=CFRunLoopRunInMode(mainMode,0.01,0);
    }
    private static void OnMain(Action action)
    {
        var done=new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        Post(()=>{try{action();done.SetResult();}catch(Exception e){done.SetException(e);}});
        done.Task.WaitAsync(Timeout).GetAwaiter().GetResult();
    }
    private static void Run(Task work,int seconds=90)
    {
        var limit=Stopwatch.StartNew();
        while(!work.IsCompleted){
            if(limit.Elapsed>TimeSpan.FromSeconds(seconds))throw new TimeoutException("Main-loop host work");
            Pump();
            Thread.Sleep(1);
        }
        work.GetAwaiter().GetResult();
    }
    private static void Missing()
    {
        Check(MidiContext.TryCreate().Error?.Failure==MidiFailure.ProcessInitializationRequired,"ordinary factory prerequisite");
        if(OperatingSystem.IsMacOSVersionAtLeast(15))
            Check(MidiContext.TryInitializeProcess().Error?.Failure==MidiFailure.MainThreadDispatcherRequired,"missing dispatcher prerequisite");
    }
    private static void DispatchFailureSuite(string mode)
    {
        Action? late=null;
        Action<Action> dispatcher=mode switch {
            "wrong-thread"=>action=>action(),
            "throw"=>_=>throw new InvalidOperationException("host refused"),
            "late"=>action=>Volatile.Write(ref late,action),
            "throw-after-post"=>action=>{Volatile.Write(ref late,action);throw new InvalidOperationException("host threw after posting");},
            _=>throw new ArgumentException(mode)
        };
        Run(Task.Run(()=>{
            var result=MidiContext.TryInitializeProcess(dispatcher);
            Check(result.Error?.Failure==MidiFailure.MainThreadDispatchFailed,$"{mode}: {result.Error?.Diagnostic}");
            Check(!MidiContext.TryCreate().IsAvailable,"failed dispatch not ready");
        }),30);
        Volatile.Read(ref late)?.Invoke();
        Check(!MidiContext.TryInitializeProcess(Post).IsInitialized&&!MidiContext.TryCreate().IsAvailable,"late/failed work cannot restore readiness");
    }
#if !PACKAGE_CONSUMER
    private sealed class CollectibleConsumer : AssemblyLoadContext
    {
        internal CollectibleConsumer():base(isCollectible:true){}
        protected override nint LoadUnmanagedDll(string name)=>
            name=="DQD.MIDI.Native"?LoadUnmanagedDllFromPath(Path.Combine(AppContext.BaseDirectory,"libDQD.MIDI.Native.dylib")):0;
    }
    private sealed class DispatchProbe
    {
        internal void PostWork(Action action)=>Post(action);
    }
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static (WeakReference Alc,WeakReference Dispatcher) CollectiblePreparation()
    {
        var alc=new CollectibleConsumer();
        var probe=new DispatchProbe();
        var assembly=alc.LoadFromAssemblyPath(Path.Combine(AppContext.BaseDirectory,"DQD.MIDI.dll"));
        var contextType=assembly.GetType("DQD.MIDI.MidiContext",throwOnError:true)!;
        var preparation=contextType.GetMethod("TryInitializeProcess")!.Invoke(null,new object[]{(Action<Action>)probe.PostWork})!;
        Check((bool)preparation.GetType().GetProperty("IsInitialized")!.GetValue(preparation)!,"collectible caller prepares native process");
        var availability=contextType.GetMethod("TryCreate")!.Invoke(null,null)!;
        var context=availability.GetType().GetProperty("Context")!.GetValue(availability) as IDisposable;
        Check(context!=null,"collectible caller creates native context");
        context!.Dispose();
        var weak=(new WeakReference(alc),new WeakReference(probe));
        alc.Unload();return weak;
    }
    private static void CollectibleSuite()
    {
        var task=Task.Run(CollectiblePreparation);Run(task);
        var weak=task.Result;
        var deadline=Stopwatch.StartNew();
        while((weak.Alc.IsAlive||weak.Dispatcher.IsAlive)&&deadline.Elapsed<Timeout){
            GC.Collect();GC.WaitForPendingFinalizers();GC.Collect();
            Pump();Thread.Sleep(10);
        }
        Check(!weak.Dispatcher.IsAlive,"process preparation does not retain dispatcher target");
        Check(!weak.Alc.IsAlive,"native process anchor does not root collectible managed context");
        Check(MidiContext.TryInitializeProcess(_=>throw new Exception("already prepared by unloaded consumer")).IsInitialized,"same native image remains prepared across ALC unload");
        using var fresh=Context();Check(fresh.GetInventory().IsAuthoritative,"ordinary native context after collectible unload");
    }
#endif
    public static int Main(string[] args)
    {
        Console.WriteLine($"OS={RuntimeInformation.OSDescription}; process={RuntimeInformation.ProcessArchitecture}; runtime={RuntimeInformation.FrameworkDescription}; Stopwatch={Stopwatch.Frequency}");
        Check(pthread_main_np()!=0,"managed entry point on native main");
        var cf=NativeLibrary.Load("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation");
        mainMode=Marshal.ReadIntPtr(NativeLibrary.GetExport(cf,"kCFRunLoopDefaultMode"));
        Missing();
        string mode=args.Length>1?args[1]:"main";
#if !PACKAGE_CONSUMER
        if(mode=="collectible")CollectibleSuite();
        else
#endif
        if(mode is "wrong-thread" or "throw" or "late" or "throw-after-post"){
            if(OperatingSystem.IsMacOSVersionAtLeast(15))DispatchFailureSuite(mode);
            else Console.WriteLine("metadata API unavailable on older runtime; dispatcher failure not applicable");
        }else{
            if(mode=="main"){
                var result=MidiContext.TryInitializeProcess(_=>throw new Exception("main must not post"));
                Check(result.IsInitialized,$"inline preparation: {result.Error?.Diagnostic}");
            }else{
                var preparation=Task.Run(()=>MidiContext.TryInitializeProcess(a=>Post(()=>{a();a();})));
                if(OperatingSystem.IsMacOSVersionAtLeast(15)){
                    Until(()=>!MainActions.IsEmpty,"worker posted to OS main");
                    Check(MidiContext.TryInitializeProcess(Post).Error?.Failure==MidiFailure.ProcessInitializationInProgress,"nonblocking overlap on main");
                    Check(MidiContext.TryCreate().Error?.Failure==MidiFailure.ProcessInitializationRequired,"pending transaction not ready");
                }
                Run(preparation);
                Check(preparation.Result.IsInitialized,$"worker preparation, duplicate action: {preparation.Result.Error?.Diagnostic}");
            }
            Check(MidiContext.TryInitializeProcess(_=>throw new Exception("repeat must not post")).IsInitialized,"repeat preparation");
            Run(Task.Run(()=>{
                using(var peer=new Peer(args[0]))
                {
                    switch(mode)
                    {
                        case "main":MainSuite(peer);break;
                        case "offline":OfflineSuite(peer);break;
                        case "metadata":MetadataSuite(peer);break;
                        case "metadata-discovery":MetadataDiscoverySuite(peer);break;
                        case "metadata-notice":MetadataNoticeSuite(peer);break;
                        case "metadata-static":MetadataStaticSuite(peer);break;
                        case "history":HistorySuite(peer);break;
                        case "ownership":OwnershipSuite(peer);break;
                        default:throw new ArgumentException("Unknown test mode.");
                    }
                }
                OnMain(()=>{using var last=Context();Check(last.GetInventory().IsAuthoritative,"main context recreation after peer/context exit");last.Refresh();});
            }),140);
        }
        Console.WriteLine($"B3 production public consumer {mode}: {assertions} assertions");
        return 0;
    }
}
