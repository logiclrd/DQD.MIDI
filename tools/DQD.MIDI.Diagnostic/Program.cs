using System.Diagnostics;
using System.Runtime.InteropServices;
using DQD.MIDI;

internal static class Program
{
    private const string Usage = "Usage: DQD.MIDI.Diagnostic [list | watch [seconds] | listen [group [seconds]] | send <channel> <program> [group]]; group/channel 0..15, program 0..127, seconds 1..3600. Listen/send prompt for an index from the current snapshot; enter blank to cancel.";
    private sealed record Command(string Name, int Group = 0, int Channel = 0, int Program = 0, int Seconds = 30);

    private static int Number(string value, int min, int max) =>
        int.TryParse(value, out int result) && result >= min && result <= max
            ? result : throw new ArgumentException($"Invalid value '{value}': expected {min}..{max}.");

    private static Command Parse(string[] args) => args switch
    {
        [] or ["list"] => new("list"),
        ["watch"] => new("watch"),
        ["watch", var seconds] => new("watch", Seconds: Number(seconds, 1, 3600)),
        ["listen"] => new("listen"),
        ["listen", var group] => new("listen", Group: Number(group, 0, 15)),
        ["listen", var group, var seconds] => new("listen", Group: Number(group, 0, 15), Seconds: Number(seconds, 1, 3600)),
        ["send", var channel, var program] => new("send", Channel: Number(channel, 0, 15), Program: Number(program, 0, 127)),
        ["send", var channel, var program, var group] => new("send", Group: Number(group, 0, 15), Channel: Number(channel, 0, 15), Program: Number(program, 0, 127)),
        _ => throw new ArgumentException(Usage)
    };

    private static void Diagnostic(MidiDiagnostic? d)
    {
        if (d is not null)
            Console.WriteLine($"  operation={d.Operation}; domain={d.NativeDomain}; code={d.NativeCode}; text={d.Message}");
    }

    private static int Error(MidiTransportException error)
    {
        Console.WriteLine($"MIDI failure: {error.Failure}");
        Diagnostic(error.Diagnostic);
        return 3;
    }

    private static void Endpoint(MidiEndpoint e)
    {
        Console.WriteLine($"{e.Direction}: {e.Name} [{e.Detail}] addressable=0x{e.AddressableGroups:X4} supported=0x{e.SupportedGroups:X4} unsupported=0x{e.UnsupportedGroups:X4}");
        Console.WriteLine("  " + string.Join(" ", Enumerable.Range(0, 16).Select(g =>
            $"{g}:{e.GetGroupSupport(g)}{((e.AddressableGroups & (1 << g)) == 0 ? "(not addressable)" : "")}")));
    }

    private static void Inventory(MidiInventory snapshot)
    {
        Console.WriteLine($"Inventory revision={snapshot.Revision}; IsAuthoritative={snapshot.IsAuthoritative}; count={snapshot.Endpoints.Length}");
        Diagnostic(snapshot.Diagnostic);
        for (int i = 0; i < snapshot.Endpoints.Length; i++)
        {
            Console.Write($"[{i}] ");
            Endpoint(snapshot.Endpoints[i]);
        }
    }

    private static void Changes(MidiContext context)
    {
        while (context.TryReadChange() is { } change)
        {
            Console.WriteLine($"Change revision={change.Revision} {change.Kind} reason={change.Reason}");
            if (change.Endpoint is { } endpoint) Endpoint(endpoint);
            if (change.Kind is TopologyChangeKind.Recovered or TopologyChangeKind.Invalidated)
                Inventory(context.GetInventory());
        }
    }

    private static void Terminal(MidiConnection connection)
    {
        if (connection.Terminal is { } terminal)
        {
            Console.WriteLine($"Terminal generation={connection.Generation} reason={terminal.Reason}");
            Diagnostic(terminal.Diagnostic);
        }
    }

    private static (MidiContext Context, MidiInventory Inventory) EstablishInitialInventory(MainHost host)
    {
        // Ensure initial Mac metadata scan takes place on actual main.
        MidiAvailability? availability = null;
        host.OnMain(() => availability = MidiContext.TryCreate());
        if (availability!.Error is { } error) throw error;
        var context = availability.Context ?? throw new InvalidOperationException("No context or diagnostic");
        try
        {
            var inventory = context.GetInventory();
            if (!inventory.IsAuthoritative)
                throw new MidiTransportException(MidiFailure.HistoryLost,
                    inventory.Diagnostic ?? new("initial inventory", 0, 0, "Observation history lost."));
            return (context, inventory);
        }
        catch
        {
            context.Dispose();
            throw;
        }
    }

    private static int Execute(MainHost host, Command cmd, CancellationToken stop)
    {
        // Preparation is fail-closed; never retry it after native activation.
        var preparation = MidiContext.TryInitializeProcess(host.Post);
        if (preparation.Error is { } prepError) return Error(prepError);
        // On macOS the delay occurs on the worker, leaving the OS main loop
        // free to reconcile. No selection or route exists until this succeeds.
        var initial = StartupRetry.Run(() => EstablishInitialInventory(host), error =>
        {
            Console.WriteLine("Initial inventory HistoryLost; retrying with a fresh context.");
            Diagnostic(error.Diagnostic);
        }, stop, TimeSpan.FromSeconds(5), TimeSpan.FromMilliseconds(100));
        using var context = initial.Context;
        var inventory = initial.Inventory;
        Console.WriteLine("MIDI available; context created.");
        Inventory(inventory);
        if (cmd.Name == "list") return inventory.IsAuthoritative ? 0 : 3;
        if (cmd.Name == "watch")
        {
            Console.WriteLine("Explicit refresh.");
            host.OnMain(context.Refresh);
            Inventory(context.GetInventory());
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(stop);
            timeout.CancelAfter(TimeSpan.FromSeconds(cmd.Seconds));
            try
            {
                while (!timeout.IsCancellationRequested)
                {
                    ulong observed = context.ActivityVersion;
                    Changes(context);
                    context.WaitForActivity(observed, timeout.Token);
                }
            }
            catch (OperationCanceledException) when (timeout.IsCancellationRequested) { }
            finally { Console.WriteLine("Watch stopped; disposing context."); }
            return 0;
        }
        if (!inventory.IsAuthoritative) { Console.WriteLine("No authoritative selection; refresh/list again."); return 3; }
        var direction = cmd.Name == "listen" ? MidiDirection.Input : MidiDirection.Output;
        Console.WriteLine($"Select {direction} from this snapshot only, group {cmd.Group} (blank cancels):");
        // ReadLine occupies a host-owned thread, never the OS main loop. The
        // cancellable wait lets Ctrl+C end without waiting for another keystroke.
        var answer = Task.Run(Console.ReadLine, CancellationToken.None).WaitAsync(stop).GetAwaiter().GetResult();
        if (string.IsNullOrWhiteSpace(answer)) return 0;
        if (!int.TryParse(answer, out int index) || index < 0 || index >= inventory.Endpoints.Length)
            throw new ArgumentException("Invalid selection; no route opened.");
        var selected = inventory.Endpoints[index];
        if (selected.Direction != direction || (selected.AddressableGroups & (1 << cmd.Group)) == 0 ||
            selected.GetGroupSupport(cmd.Group) == GroupSupport.Unsupported)
            throw new ArgumentException("Wrong direction or group not selectable; no route opened.");
        stop.ThrowIfCancellationRequested();
        MidiConnection connection = direction == MidiDirection.Input
            ? context.OpenInput(selected, cmd.Group, stop) : context.OpenOutput(selected, cmd.Group, stop);
        using (connection)
        {
            Console.WriteLine($"Opened {direction}, {selected.Detail}, group={connection.Group}, generation={connection.Generation}");
            try
            {
                if (cmd.Name == "send")
                {
                    stop.ThrowIfCancellationRequested();
                    var message = new MidiMessage((byte)(0xc0 | cmd.Channel), (byte)cmd.Program);
                    connection.Send(message);
                    Console.WriteLine($"Native acceptance (not delivery): {message.Status:X2} {message.Data1:X2}");
                }
                else
                {
                    using var timeout = CancellationTokenSource.CreateLinkedTokenSource(stop);
                    timeout.CancelAfter(TimeSpan.FromSeconds(cmd.Seconds));
                    try
                    {
                        while (!timeout.IsCancellationRequested)
                        {
                            ulong observed = context.ActivityVersion;
                            Changes(context);
                            while (!timeout.IsCancellationRequested && connection.TryRead() is { } received)
                            {
                                var m = received.Message;
                                string bytes = m.Length == 2 ? $"{m.Status:X2} {m.Data1:X2}" : $"{m.Status:X2} {m.Data1:X2} {m.Data2:X2}";
                                Console.WriteLine($"RX {bytes} group={received.Group} generation={received.Generation} sequence={received.Sequence} ticks={received.Timestamp} frequency={Stopwatch.Frequency}");
                            }
                            if (connection.Terminal is not null) return 3;
                            context.WaitForActivity(observed, timeout.Token);
                        }
                    }
                    catch (OperationCanceledException) when (timeout.IsCancellationRequested) { }
                }
                return 0;
            }
            finally
            {
                connection.Dispose();
                Terminal(connection);
                Console.WriteLine("Route disposed.");
            }
        }
    }

    public static int Main(string[] args)
    {
        if (args is ["--help"] or ["-h"]) { Console.WriteLine(Usage); return 0; }
        Console.WriteLine($"OS={RuntimeInformation.OSDescription}; OS architecture={RuntimeInformation.OSArchitecture}; process={RuntimeInformation.ProcessArchitecture}; runtime={RuntimeInformation.FrameworkDescription}; Stopwatch.Frequency={Stopwatch.Frequency}");
        using var cancellation = new CancellationTokenSource();
        ConsoleCancelEventHandler cancel = (_, e) => { e.Cancel = true; cancellation.Cancel(); };
        Console.CancelKeyPress += cancel;
        try
        {
            var command = Parse(args);
            var host = new MainHost();
            return host.Run(() => Execute(host, command, cancellation.Token));
        }
        catch (ArgumentException e) { Console.WriteLine(e.Message); Console.WriteLine(Usage); return 2; }
        catch (MidiTransportException e) { return Error(e); }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested) { Console.WriteLine("Cancelled."); return 0; }
        finally { Console.CancelKeyPress -= cancel; }
    }
}
