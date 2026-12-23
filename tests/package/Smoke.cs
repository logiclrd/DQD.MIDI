using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using DQD.MIDI;

internal static class Smoke
{
    private static int assertions;
    private static void Check(bool condition, string detail)
    {
        if (!condition) throw new Exception("Assertion failed: " + detail);
        assertions++;
    }
    private static void Describe(MidiTransportException? e) =>
        Console.WriteLine($"Failure={e?.Failure}; diagnostic={e?.Diagnostic}");

    private static bool NativeLoaded()
    {
        if (OperatingSystem.IsLinux())
            return File.ReadLines("/proc/self/maps").Any(l => l.Contains("libDQD.MIDI.Native.so", StringComparison.Ordinal));
        if (OperatingSystem.IsWindows())
        {
            using var p = Process.GetCurrentProcess();
            return p.Modules.Cast<ProcessModule>().Any(m => m.ModuleName == "DQD.MIDI.Native.dll");
        }
        return false; // Mac verifies unprepared creation; no dyld introspection needed.
    }

    private static void Inventory(MidiContext context)
    {
        var inventory = context.GetInventory();
        Console.WriteLine($"revision={inventory.Revision} authoritative={inventory.IsAuthoritative} count={inventory.Endpoints.Length} warning={inventory.Diagnostic}");
        Check(inventory.IsAuthoritative || inventory.Endpoints.IsEmpty, "nonauthoritative has no selectable endpoints");
        foreach (var endpoint in inventory.Endpoints)
        {
            Console.WriteLine($"{endpoint.Direction}: {endpoint.Name} {endpoint.Detail}; addressable={endpoint.AddressableGroups:X4} supported={endpoint.SupportedGroups:X4} unsupported={endpoint.UnsupportedGroups:X4}");
            Check((endpoint.SupportedGroups & endpoint.UnsupportedGroups) == 0, "disjoint group knowledge");
            Check(endpoint.AddressableGroups == (OperatingSystem.IsMacOS() ? 65535 : 1), "addressability");
            for (int i = 0; i < 16; i++) Console.Write($"{i}:{endpoint.GetGroupSupport(i)} ");
            Console.WriteLine();
        }
    }

    private static void StartupRetryPolicy()
    {
        var history = new MidiTransportException(MidiFailure.HistoryLost, new("observer", 1, 10, "reconciliation pending"));
        var unavailable = new MidiTransportException(MidiFailure.Unavailable, new("initialize", 1, 0, "unavailable"));
        var budget = TimeSpan.FromSeconds(5);
        int attempts = 0, reports = 0;
        int value = StartupRetry.Run(() =>
        {
            if (++attempts < 3) throw history;
            return 42;
        }, e =>
        {
            Check(ReferenceEquals(e, history), "retry reports the exact HistoryLost failure");
            reports++;
        }, CancellationToken.None, budget, TimeSpan.Zero);
        Check(value == 42 && attempts == 3 && reports == 2, "fresh startup retry succeeds");

        void Refuse(MidiTransportException failure, TimeSpan limit)
        {
            attempts = reports = 0;
            try
            {
                _ = StartupRetry.Run<int>(() => { attempts++; throw failure; }, _ => reports++,
                    CancellationToken.None, limit, TimeSpan.Zero);
                throw new Exception("Expected startup failure");
            }
            catch (MidiTransportException e)
            {
                Check(ReferenceEquals(e, failure) && attempts == 1 && reports == 0,
                    "non-history or exhausted startup failure unchanged");
            }
        }
        Refuse(unavailable, budget);
        Refuse(history, TimeSpan.Zero);

        using var stop = new CancellationTokenSource();
        attempts = 0;
        try
        {
            _ = StartupRetry.Run<int>(() => { attempts++; throw history; }, _ => stop.Cancel(),
                stop.Token, budget, TimeSpan.FromMilliseconds(100));
            throw new Exception("Expected cancellation");
        }
        catch (OperationCanceledException)
        {
            Check(attempts == 1, "cancellation interrupts retry before another attempt");
        }
        Console.WriteLine("Diagnostic initial observation retry policy: PASS");
    }

    private static int Run(MainHost host, string mode)
    {
        if (mode != "positive")
        {
            var failed = MidiContext.TryCreate();
            Describe(failed.Error);
            using (failed.Context)
                Check(!failed.IsAvailable && failed.Error is not null, "negative must not create context");
            var e = failed.Error!;
            if (mode == "shim")
                Check(e.Failure == MidiFailure.Unavailable && e.Diagnostic.Operation == "initialization" &&
                      e.Diagnostic.Message == "Test-only backend.", "test flag refused");
            else if (mode == "incompatible")
                Check(e.Failure == MidiFailure.Incompatible && e.Diagnostic.Operation == "ABI negotiation", "ABI refused");
            else
                Check(e.Failure == MidiFailure.Unavailable && e.Diagnostic.Operation == "load native backend",
                    "native loader failure");
            var prep = MidiContext.TryInitializeProcess(host.Post);
            Describe(prep.Error);
            Check(!prep.IsInitialized && prep.Error is { } pe && pe.Failure == e.Failure &&
                  pe.Diagnostic.Operation == e.Diagnostic.Operation, "preparation also fails closed");
        }
        else
        {
            StartupRetryPolicy();
            if (OperatingSystem.IsMacOS())
            {
                Check(MidiContext.TryCreate().Error?.Failure == MidiFailure.ProcessInitializationRequired, "unprepared macOS");
                if (OperatingSystem.IsMacOSVersionAtLeast(15))
                    Check(MidiContext.TryInitializeProcess().Error?.Failure == MidiFailure.MainThreadDispatcherRequired,
                        "missing actual-main dispatcher");
            }
            var prep = MidiContext.TryInitializeProcess(host.Post);
            Describe(prep.Error);
            Check(prep.IsInitialized, "real production ABI and Stopwatch negotiation/preparation");
            for (int i = 0; i < 3; i++)
            {
                MidiAvailability? a = null;
                host.OnMain(() => a = MidiContext.TryCreate());
                var availability = a!;
                if (availability.Context is not { } context)
                {
                    Describe(availability.Error);
                    Check(OperatingSystem.IsLinux() && availability.Error?.Diagnostic is
                        { Operation: "initialize", NativeDomain: 7, NativeCode: < 0 },
                        "only recognized actual ALSA service unavailability accepted");
                    Console.WriteLine("Provider unavailable; real native loader/ABI passed; no MIDI I/O.");
                    continue;
                }
                using (context)
                {
                    Check(availability.Error is null, "context success");
                    Inventory(context);
                    host.OnMain(context.Refresh);
                    Inventory(context);
                    while (context.TryReadChange() is { } change)
                        Console.WriteLine($"revision={change.Revision} change={change.Kind} {change.Reason}");
                    MidiAvailability? b = null;
                    host.OnMain(() => b = MidiContext.TryCreate());
                    using var second = b?.Context ?? throw new Exception("Independent context unavailable: " + b?.Error?.Diagnostic);
                    Inventory(second);
                }
            }
        }
        Check(Enumerable.Range(1, 20).Sum() == 210, "unrelated managed operation remains usable");
        Console.WriteLine($"PACKAGE SMOKE {mode}: PASS; assertions={assertions}");
        return 0;
    }

    public static int Main(string[] args)
    {
        Console.WriteLine($"OS={RuntimeInformation.OSDescription}; OS arch={RuntimeInformation.OSArchitecture}; process={RuntimeInformation.ProcessArchitecture}; runtime={RuntimeInformation.FrameworkDescription}; Stopwatch.Frequency={Stopwatch.Frequency}; app={AppContext.BaseDirectory}; CWD={Environment.CurrentDirectory}");
        Check(RuntimeInformation.OSArchitecture == RuntimeInformation.ProcessArchitecture, "native architecture");
        Check(!NativeLoaded(), "before managed assembly load");
        var assembly = Assembly.Load("DQD.MIDI");
        var version = assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
        Console.WriteLine($"Managed={assembly.Location}; version={version}");
        Check(version == args[0] + "+" + args[3], "candidate managed version and source revision");
        if (Version.TryParse(args[0], out var stable) && stable.Build >= 0 && stable.Revision < 0)
            Check(assembly.GetName().Version == new Version(stable.Major, stable.Minor, stable.Build, 0),
                "stable assembly version");
        Check(!NativeLoaded(), "managed assembly load does not load native backend");
        var mode = args.Length > 1 ? args[1] : "positive";
        var runtimePath = Path.TrimEndingDirectorySeparator(Path.GetFullPath(RuntimeEnvironment.GetRuntimeDirectory()));
        var appPath = Path.TrimEndingDirectorySeparator(Path.GetFullPath(AppContext.BaseDirectory));
        Console.WriteLine($"Actual runtime directory={runtimePath}");
        if (args.Length > 2 && args[2] == "self-contained")
            Check(runtimePath == appPath, "self-contained runtime loaded from publish directory");
        var host = new MainHost();
        return host.Run(() => Run(host, mode));
    }
}

