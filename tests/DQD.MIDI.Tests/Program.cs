using System.Diagnostics;
using System.Runtime.InteropServices;
using DQD.MIDI;

internal static class Program
{
    private static int assertions;
    private static readonly TimeSpan Timeout = TimeSpan.FromSeconds(10);
    private static void Check(bool condition, string message = "")
    { Interlocked.Increment(ref assertions); if(!condition) throw new Exception("Assertion failed: "+message); }
    private static T Throws<T>(Action body) where T:Exception
    { try {body();} catch(T ex){Check(true);return ex;} throw new Exception("Expected "+typeof(T).Name); }
    private static MidiContext New() => MidiContext.CreateForTest().Context ?? throw new Exception("fixture unavailable");
    private static MidiEndpoint Get(MidiContext c,MidiDirection dir,string? name=null) =>
        c.GetInventory().Endpoints.Single(x=>x.Direction==dir&&(name==null||x.Name==name));
    private static void Drain(MidiContext c){while(c.TryReadChange()!=null) {}}
    private static void Eventually(Func<bool> condition)
    { Check(SpinWait.SpinUntil(condition,Timeout),"barrier timed out"); }
    private static T Result<T>(Task<T> t) => t.WaitAsync(Timeout).GetAwaiter().GetResult();
    private static void Done(Task t) => t.WaitAsync(Timeout).GetAwaiter().GetResult();
    private static void Test(string name,Action body)
    { int before=assertions;body();Check(Fixture.dm_test_contexts()==0,"contexts leaked");Console.WriteLine($"{name}: PASS ({assertions-before} assertions)"); }

    private static void T1()
    {
        Check(!MidiContext.TryCreate().IsAvailable,"fake advertised as production");
        Check(!MidiContext.TryInitializeProcess().IsInitialized,"test-only prep rejected");
        for(int i=0;i<10;i++)
            Check(MidiContext.InitializeProcessForTest(_=>throw new Exception("no-op must not dispatch")).IsInitialized&&Fixture.dm_test_contexts()==0);
        Fixture.dm_test_mode(128);
        Check(MidiContext.InitializeProcessForTest().Error is { Failure:MidiFailure.NativeFailure,
            Diagnostic: { NativeCode:8, Operation:"initialize process" } });
        Fixture.dm_test_mode(256);
        Check(MidiContext.CreateForTest().Error is { Failure:MidiFailure.ProcessInitializationRequired,
            Diagnostic: { NativeCode:9, Operation:"initialize" } });
        foreach(uint flag in new uint[]{1,2,4,512,1024,2048,4096})
        {
            Fixture.dm_test_mode(flag);
            Check(MidiContext.InitializeProcessForTest().Error?.Failure==MidiFailure.Incompatible);
            Check(MidiContext.CreateForTest().Error?.Failure==MidiFailure.Incompatible);
        }
        foreach(uint flag in new uint[]{1,2,4,8,16})
        {
            Fixture.dm_test_mode(flag);
            var failure=MidiContext.CreateForTest();
            Check(!failure.IsAvailable&&failure.Error!=null);
        }
        Fixture.dm_test_mode(32);
        using(var c=New()){Check(c.GetInventory().Endpoints.Single().Name=="B");Check(c.TryReadChange()==null);}
        Fixture.dm_test_mode(0);
        for(int i=0;i<10;i++)
        {
            using var a=New();using var b=New();
            Check(a.GetInventory().IsAuthoritative&&a.GetInventory().Endpoints.IsEmpty);
            Fixture.Upsert(a,1,MidiDirection.Input,"A");
            Check(b.GetInventory().Endpoints.IsEmpty);
            a.Dispose();
            Check(b.GetInventory().IsAuthoritative);
        }
        Fixture.dm_test_mode(64);
        using(var retained=New()){Fixture.Upsert(retained,1,MidiDirection.Input,"retained");}
        Check(Fixture.dm_test_retained()==1);
        using(var retained=New()){Check(retained.GetInventory().Endpoints.IsEmpty&&Fixture.Slots(retained)==0);}
        Fixture.dm_test_mode(0);
    }
    private static void T2()
    {
        using var c=New();
        Fixture.Upsert(c,1,MidiDirection.Input,"in");Fixture.Upsert(c,2,MidiDirection.Output,"out");
        using var input=c.OpenInput(Get(c,MidiDirection.Input));using var output=c.OpenOutput(Get(c,MidiDirection.Output));
        foreach(int ch in new[]{0,15})
        foreach(int family in Enumerable.Range(8,7))
        foreach(byte value in new byte[]{0,127})
        {
            byte status=(byte)(family*16+ch);
            byte[] bytes=family is 12 or 13 ? [status,value] : [status,value,(byte)(127-value)];
            var m=MidiMessage.FromBytes(bytes);
            Check(m.Channel==ch&&m.Length==bytes.Length);
            Check(Fixture.Capture(c,input.Generation,0,123,bytes));
            Check(input.TryRead()!.Value.Message==m);
            output.Send(m);Check(Fixture.Sent(c).Bytes.SequenceEqual(bytes));
        }
        var bend=new MidiMessage(0xe0,1,64);output.Send(bend);Check(Fixture.Sent(c).Bytes.SequenceEqual(new byte[]{0xe0,1,64}));
        output.Send(new(0xc0,42));Check(Fixture.Sent(c).Bytes.SequenceEqual(new byte[]{0xc0,42}));
        Throws<ArgumentException>(()=>output.Send(default));
        foreach(byte[] bad in new byte[][]{[],[0x90,1],[0xc0,1,2],[0x70,1,2],[0x90,128,0],[0xf8]})
            Throws<ArgumentException>(()=>MidiMessage.FromBytes(bad));
        Check(!Fixture.Capture(c,input.Generation,0,123,0xf8));
        Check(Fixture.Capture(c,input.Generation,0,123,0x90,1,0));Check(input.TryRead()!.Value.Message.Status==0x90);
        Check(!Fixture.Capture(c,input.Generation,0,123,0x90,1));
        Check(input.Terminal?.Reason==TerminalReason.RouteFailure&&input.TryRead()==null);
        Check(input.Terminal?.Diagnostic?.Operation=="receive");
        Check(output.Terminal==null);
        Fixture.Flags(c,4);
        Check(Throws<MidiTransportException>(()=>output.Send(new(0xc0,42))).Diagnostic.NativeCode==4);
        Check(output.Terminal?.Reason==TerminalReason.RouteFailure);Check(output.Terminal?.Diagnostic?.Operation=="send");Check(Fixture.Sent(c).Count==30);
    }
    private static void T3()
    {
        using var a=New();using var b=New();
        Fixture.Upsert(a,1,MidiDirection.Input,"鍵盤");Fixture.Upsert(a,2,MidiDirection.Input,"鍵盤");
        Fixture.Upsert(a,1,MidiDirection.Output,"鍵盤");
        var first=a.GetInventory();Check(first.Endpoints.Length==3);
        var input=first.Endpoints[0];var unaffected=first.Endpoints[1];
        Check(input.Detail!=unaffected.Detail);
        Fixture.Flags(a,32);
        Check(a.GetInventory().Endpoints[^1].SamePresenceAs(input));
        Fixture.Flags(a,128);
        var withWarning=a.GetInventory();
        Check(withWarning.IsAuthoritative&&withWarning.Endpoints.Length==3);
        Check(withWarning.Diagnostic is { NativeCode:10, Operation:"observer" });
        Fixture.Flags(a,0);
        Check(a.GetInventory().Diagnostic==null);
        Drain(a);Fixture.Upsert(a,1,MidiDirection.Input,"renamed");
        Check(Get(a,MidiDirection.Input,"renamed").SamePresenceAs(input));
        Throws<ArgumentException>(()=>b.OpenInput(input));Throws<ArgumentException>(()=>a.OpenOutput(input));
        Fixture.Remove(a,1,MidiDirection.Input);Fixture.Upsert(a,1,MidiDirection.Input,"renamed");
        a.Refresh();
        var fresh=Get(a,MidiDirection.Input,"renamed");Check(!fresh.SamePresenceAs(input));
        Check(a.GetInventory().Endpoints.Any(e=>e.SamePresenceAs(unaffected)));
        Check(a.TryReadChange()!.Kind==TopologyChangeKind.Upsert);
        Check(a.TryReadChange()!.Kind==TopologyChangeKind.Removed);
        Check(a.TryReadChange()!.Kind==TopologyChangeKind.Upsert);
        Check(Throws<MidiTransportException>(()=>a.OpenInput(input)).Failure==MidiFailure.Stale);
        Fixture.Invalidate(a);Check(!a.GetInventory().IsAuthoritative);
        a.Refresh();Check(a.GetInventory().IsAuthoritative);
        Check(!Get(a,MidiDirection.Input,"renamed").SamePresenceAs(fresh));
        Check(a.TryReadChange()!.Kind==TopologyChangeKind.Invalidated);Check(a.TryReadChange()!.Kind==TopologyChangeKind.Recovered);
        Fixture.Invalidate(a,true);Check(a.GetInventory().Diagnostic is { NativeCode:2, Operation:"observer" });Check(Throws<MidiTransportException>(a.Refresh).Failure==MidiFailure.HistoryLost);
    }
    private static void T4()
    {
        using var c=New();
        Fixture.Upsert(c,1,MidiDirection.Input,"groups",65535,1,2);
        var e=Get(c,MidiDirection.Input);Check(e.GetGroupSupport(0)==GroupSupport.Supported&&e.GetGroupSupport(1)==GroupSupport.Unsupported&&e.GetGroupSupport(3)==GroupSupport.Unknown);
        using var g0=c.OpenInput(e);using var g3=c.OpenInput(e,3);
        Throws<MidiTransportException>(()=>c.OpenInput(e,1));Throws<ArgumentOutOfRangeException>(()=>c.OpenInput(e,16));
        Check(!Fixture.Capture(c,g0.Generation,3,1,0x90,60,5));
        Check(Fixture.Capture(c,g3.Generation,3,1,0x90,60,5));Check(g3.TryRead()!.Value.Group==3&&g0.TryRead()==null);
        Fixture.Upsert(c,1,MidiDirection.Input,"groups",65535,9,2);
        Check(g3.Terminal==null);
        Fixture.Upsert(c,1,MidiDirection.Input,"groups",65535,1,10);
        Check(g3.Terminal?.Reason==TerminalReason.GroupLost&&g0.Terminal==null);
        Fixture.Upsert(c,1,MidiDirection.Input,"groups",65535,9,2);
        Check(Throws<MidiTransportException>(()=>c.OpenInput(e,3)).Failure==MidiFailure.Stale);
        var restoredSelection=Get(c,MidiDirection.Input);
        using var restored=c.OpenInput(restoredSelection,3);Check(restored.Generation!=g3.Generation);
        Fixture.Ambiguity(c,1,MidiDirection.Input,3);
        Check(restored.Terminal?.Reason==TerminalReason.GroupLost&&g0.Terminal==null);
        Throws<MidiTransportException>(()=>c.OpenInput(restoredSelection,3));
        Fixture.Upsert(c,2,MidiDirection.Output,"empty",65535,0,65535);
        Throws<MidiTransportException>(()=>c.OpenOutput(Get(c,MidiDirection.Output)));
        Fixture.Upsert(c,2,MidiDirection.Output,"unknown",65535,0,0);
        using var output=c.OpenOutput(Get(c,MidiDirection.Output),15);output.Send(new(0xc0,1));Check(Fixture.Sent(c).Group==15);
        Fixture.Upsert(c,2,MidiDirection.Output,"conventional");
        Check(output.Terminal?.Reason==TerminalReason.GroupLost);
        Throws<MidiTransportException>(()=>c.OpenOutput(Get(c,MidiDirection.Output),15));
        Fixture.Upsert(c,2,MidiDirection.Output,"full",65535,65535,0);
        using var full=c.OpenOutput(Get(c,MidiDirection.Output),15);
    }
    private static void T5()
    {
        using var c=New();Fixture.Upsert(c,1,MidiDirection.Input,"in");Fixture.Upsert(c,2,MidiDirection.Output,"out");
        var e=Get(c,MidiDirection.Input);var o=Get(c,MidiDirection.Output);
        using var output=c.OpenOutput(o);
        Fixture.Flags(c,1);
        var pending=Task.Run(()=>c.OpenInput(e));Eventually(()=>Fixture.Pending(c)!=0);
        ulong provisional=Fixture.Pending(c);Check(!Fixture.Capture(c,provisional,0,42,0x90,3,4));
        Fixture.Remove(c,1,MidiDirection.Input);Fixture.Upsert(c,1,MidiDirection.Input,"in");
        Throws<MidiTransportException>(()=>Result(pending));
        Check(Fixture.Slots(c)==2);Fixture.Flags(c,0);Check(Fixture.Slots(c)==1);
        Throws<MidiTransportException>(()=>c.OpenInput(e)); // topology undrained
        Fixture.Remove(c,2,MidiDirection.Output);Fixture.Upsert(c,2,MidiDirection.Output,"out");
        Throws<MidiTransportException>(()=>output.Send(new(0xc0,1)));Check(Fixture.Sent(c).Count==0);
        Fixture.Flags(c,1);using var cancel=new CancellationTokenSource();
        pending=Task.Run(()=>c.OpenInput(Get(c,MidiDirection.Input),cancellationToken:cancel.Token));
        Eventually(()=>Fixture.Pending(c)!=0);cancel.Cancel();Throws<OperationCanceledException>(()=>Result(pending));
        Fixture.Flags(c,0);Check(Fixture.Slots(c)==0);
        Fixture.Flags(c,2);Throws<MidiTransportException>(()=>c.OpenInput(Get(c,MidiDirection.Input)));Check(Fixture.Slots(c)==0);
        Fixture.Flags(c,16);
        using var input=c.OpenInput(Get(c,MidiDirection.Input));
        Check(input.TryRead()!.Value.Timestamp==123); // captured at publish, before Open could return
        Check(Fixture.Capture(c,input.Generation,0,2,0xc0,1));Check(input.TryRead()!=null);
        using var freshOutput=c.OpenOutput(Get(c,MidiDirection.Output));
        Fixture.Flags(c,64);
        var sending=Task.Run(()=>freshOutput.Send(new(0xc0,1)));
        Eventually(()=>Fixture.SendWaiting(c));Fixture.Remove(c,2,MidiDirection.Output);
        Throws<MidiTransportException>(()=>Done(sending));Check(Fixture.Sent(c).Count==0);
        Fixture.Flags(c,1);pending=Task.Run(()=>c.OpenInput(Get(c,MidiDirection.Input)));
        Eventually(()=>Fixture.Pending(c)!=0);c.Dispose();Throws<MidiTransportException>(()=>Result(pending));Check(input.Terminal?.Reason==TerminalReason.ContextDisposed);
    }
    private static void T6()
    {
        using var c=New();Fixture.Upsert(c,1,MidiDirection.Input,"in");using var input=c.OpenInput(Get(c,MidiDirection.Input));
        using var barrier=new Barrier(4);
        var tasks=Enumerable.Range(0,4).Select(i=>Task.Factory.StartNew(()=>
        {
            Check(barrier.SignalAndWait(Timeout),"capture barrier");
            for(int j=0;j<10;j++)Check(Fixture.Capture(c,input.Generation,0,123,0x90,(byte)i,(byte)j));
        }, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default)).ToArray();
        Done(Task.WhenAll(tasks));var next=new int[4];
        for(ulong i=1;i<=40;i++)
        {
            var msg=input.TryRead()!.Value;
            Check(msg.Timestamp==123&&msg.Sequence==i&&msg.Generation==input.Generation);
            int ch=msg.Message.Data1;Check(msg.Message.Data2==next[ch]++);
        }
        Check(input.TryRead()==null);
    }
    private static void T7()
    {
        using var c=New();Fixture.Upsert(c,1,MidiDirection.Input,"a");Fixture.Upsert(c,2,MidiDirection.Input,"b");Fixture.Upsert(c,3,MidiDirection.Output,"out");
        using var a=c.OpenInput(Get(c,MidiDirection.Input,"a"));using var b=c.OpenInput(Get(c,MidiDirection.Input,"b"));using var o=c.OpenOutput(Get(c,MidiDirection.Output));
        for(int i=0;i<64;i++)Check(Fixture.Capture(c,a.Generation,0,0,0x90,1,1));
        Check(!Fixture.Capture(c,a.Generation,0,0,0x90,1,1));Check(a.TryRead()==null);var terminal=a.Terminal;
        Check(terminal?.Reason==TerminalReason.Overload);a.Dispose();Check(ReferenceEquals(terminal,a.Terminal));
        Check(Fixture.Capture(c,b.Generation,0,0,0x90,2,2));Check(b.TryRead()!=null);
        Fixture.Flags(c,4);Throws<MidiTransportException>(()=>o.Send(new(0xc0,1)));Check(b.Terminal==null);
        Check(Fixture.Capture(c,b.Generation,0,0,0x90,2,2));
        for(int i=0;i<33;i++)Fixture.Upsert(c,2,MidiDirection.Input,"b");
        Check(!c.GetInventory().IsAuthoritative&&b.TryRead()==null&&b.Terminal?.Reason==TerminalReason.HistoryLost);
        Check(c.GetInventory().Diagnostic is { NativeDomain:1, Operation:"observer" });
        Check(c.TryReadChange()!.Kind==TopologyChangeKind.Invalidated);
    }
    private static void T8()
    {
        using var c=New();Fixture.Upsert(c,1,MidiDirection.Input,"in");Fixture.Upsert(c,2,MidiDirection.Output,"out");
        var e=Get(c,MidiDirection.Input);
        for(int i=0;i<200;i++)
        {
            using var input=c.OpenInput(e);
            Check(Fixture.Capture(c,input.Generation,0,0,0x90,1,2));
            input.Dispose();Check(input.TryRead()==null&&!Fixture.Capture(c,input.Generation,0,0,0x90,1,2));
            Check(input.Terminal?.Reason==TerminalReason.Closed&&Fixture.Slots(c)==0);
        }
        using var output=c.OpenOutput(Get(c,MidiDirection.Output));
        Fixture.Flags(c,64);
        var sending=Task.Run(()=>output.Send(new(0xc0,42)));
        Eventually(()=>Fixture.SendWaiting(c));
        using var closeStarted=new ManualResetEventSlim();
        var closing=Task.Run(()=>{closeStarted.Set();output.Dispose();});
        Check(closeStarted.Wait(Timeout));
        Fixture.Flags(c,0);Done(Task.WhenAll(sending,closing));
        Check(Fixture.Sent(c).Bytes.SequenceEqual(new byte[]{0xc0,42}));
        Check(output.Terminal?.Reason==TerminalReason.Closed);
        Throws<MidiTransportException>(()=>output.Send(new(0xc0,43)));
        using var cleanup=c.OpenOutput(Get(c,MidiDirection.Output));
        Fixture.Flags(c,8);cleanup.Dispose();Check(cleanup.Terminal?.Diagnostic is { NativeCode:5, Operation:"close" });
        Fixture.Flags(c,0);
        // Data already queued, close and drain contend at the managed gate.
        using var race=c.OpenInput(e);
        Check(Fixture.Capture(c,race.Generation,0,1,0x90,60,1));
        using var drainBarrier=new Barrier(2);
        var reading=Task.Run(()=>{Check(drainBarrier.SignalAndWait(Timeout));return race.TryRead();});
        var closeInput=Task.Run(()=>{Check(drainBarrier.SignalAndWait(Timeout));race.Dispose();});
        var delivered=Result(reading);Done(closeInput);
        Check(delivered is null||delivered.Value.Generation==race.Generation);
        Check(race.TryRead()==null&&race.Terminal?.Reason==TerminalReason.Closed);
        using var stop=new CancellationTokenSource();ulong version=c.ActivityVersion;
        var waiting=Task.Run(()=>c.WaitForActivity(version,stop.Token));Eventually(()=>Fixture.Waiters(c)>0);stop.Cancel();
        Throws<OperationCanceledException>(()=>Done(waiting));
        version=c.ActivityVersion;
        using var started=new ManualResetEventSlim();
        var idle=Task.Run(()=>{started.Set();try {c.WaitForActivity(version);}catch(MidiTransportException) {}});
        Check(started.Wait(Timeout));Eventually(()=>Fixture.Waiters(c)>0);Done(Task.WhenAll(Task.Run(c.Dispose),Task.Run(c.Dispose),idle));
    }
    private static unsafe void T9()
    {
        Check(sizeof(Native.Endpoint)==1184&&sizeof(Native.Change)==1200&&sizeof(Native.Message)==32&&sizeof(Native.Api)==176);
        Native.Api api=default;
        Check(Native.GetApi(99,(uint)sizeof(Native.Api),&api)==Native.Status.Incompatible);
        Check(Native.GetApi(1,168,&api)==Native.Status.Incompatible&&api.Version==0);
        Check(Native.GetApi(2,(uint)sizeof(Native.Api),&api)==Native.Status.Incompatible&&api.Version==0);
        Check(Native.GetApi(Native.Version,168,&api)==Native.Status.Incompatible&&api.Version==0);
        Check(Native.GetApi(Native.Version,(uint)sizeof(Native.Api),&api)==Native.Status.Ok&&api.Complete);
        Check(api.Frequency()==Stopwatch.Frequency);
        for(int i=0;i<1000;i++){long before=Stopwatch.GetTimestamp(),t=api.Timestamp(),after=Stopwatch.GetTimestamp();Check(t>=before&&t<=after);}
        using var c=New();Fixture.Upsert(c,1,MidiDirection.Input,"");Fixture.Upsert(c,2,MidiDirection.Output,new byte[]{0xff,0,0x41});
        Check(Get(c,MidiDirection.Input).Name=="");Check(Get(c,MidiDirection.Output).Name=="\ufffd\0A");
        using var other=New();
        Fixture.Upsert(other,1,MidiDirection.Output,"out");using var o=other.OpenOutput(Get(other,MidiDirection.Output));
        Fixture.Flags(c,2);Fixture.Flags(other,4);
        var a=Task.Run(()=>Throws<MidiTransportException>(()=>c.OpenInput(Get(c,MidiDirection.Input))).Diagnostic.NativeCode);
        var b=Task.Run(()=>Throws<MidiTransportException>(()=>o.Send(new(0xc0,1))).Diagnostic.NativeCode);
        Check(Result(a)==3&&Result(b)==4);
    }
    private static int Main(string[] args)
    {
        Console.WriteLine($"{RuntimeInformation.OSDescription}; {RuntimeInformation.ProcessArchitecture}; {RuntimeInformation.FrameworkDescription}; Frequency={Stopwatch.Frequency}");
        if(args.Contains("--unavailable"))
        {
            var preparation=MidiContext.TryInitializeProcess();
            if(preparation.IsInitialized||preparation.Error?.Diagnostic.Operation!="load native backend")return 1;
            var availability=MidiContext.TryCreate();
            if(availability.IsAvailable||availability.Error?.Diagnostic.Operation!="load native backend")return 1;
            Console.WriteLine($"Unavailable: PASS ({availability.Error.Diagnostic.Message})");return 0;
        }
        Test("C1-T1",T1);Test("C1-T2",T2);Test("C1-T3",T3);Test("C1-T4",T4);Test("C1-T5",T5);
        Test("C1-T6",T6);Test("C1-T7",T7);Test("C1-T8",T8);Test("C1-T9",T9);
        Console.WriteLine($"PASS: {assertions} assertions");return 0;
    }
}
