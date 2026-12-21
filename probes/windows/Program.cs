using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace DQD.MIDI.WindowsProbe;

internal static class Program
{
	[DllImport("combase.dll")]
	private static extern int RoInitialize(uint initType);
	[DllImport("combase.dll")]
	private static extern void RoUninitialize();
	[DllImport("kernel32.dll")]
	private static extern int GetCurrentPackageFullName(ref uint length, IntPtr name);

	[MTAThread]
	public static int Main(string[] args)
	{
		Console.OutputEncoding = Encoding.UTF8;
		if (args is ["--self-test"])
		{
			SelfTests.Run();
			return 0;
		}

		if (!OperatingSystem.IsWindows())
		{
			Console.Error.WriteLine("BLOCKED: native probe requires Windows.");
			return 2;
		}

		uint length = 0;
		int package = GetCurrentPackageFullName(ref length, IntPtr.Zero);
		Console.WriteLine($"Host: OS={Environment.OSVersion}; runtime={RuntimeInformation.FrameworkDescription}; " +
			$"process={RuntimeInformation.ProcessArchitecture}; OS arch={RuntimeInformation.OSArchitecture}; " +
			$"64bit={Environment.Is64BitProcess}; Stopwatch.Frequency={Stopwatch.Frequency}; " +
			$"package status={package} (15700=unpackaged, 122=package identity present)");
		if (package != 15700)
		{
			Console.Error.WriteLine("BLOCKED: probe requires confirmed absence of package identity.");
			return 2;
		}
		int hr = RoInitialize(1);
		Console.WriteLine($"RoInitialize(MTA): 0x{hr:X8}");
		if (hr < 0)
			return 2;
		try
		{
			return Run(args).GetAwaiter().GetResult();
		}
		catch (Exception ex)
		{
			Console.Error.WriteLine(ex);
			return 2;
		}
		finally { RoUninitialize(); }
	}

	private static async Task<int> Run(string[] args)
	{
		int mainThread = Environment.CurrentManagedThreadId;
		bool smoke = args is ["--smoke"];
		if (args.Length != 0 && !smoke)
			throw new ArgumentException("Use no arguments, --smoke, or --self-test.");

		await using var trace = new Trace();
		await using var probe = new Probe(trace);
		probe.Start();
		if (smoke)
		{
			bool ready = await probe.WaitInventory();
			await probe.Stop();
			return ready && !probe.Failed ? 0 : 1;
		}

		return RunCommands(probe, trace, mainThread);
	}

	// This interpreter owns the dedicated MTA main thread. Do not await here:
	// a continuation can run inline on a WinRT completion thread and block
	// that thread on the next Console.ReadLine(), starving MIDI callbacks.
	private static int RunCommands(Probe probe, Trace trace, int mainThread)
	{
		trace.Log("command-loop-started", new { mainThread });
		Console.Error.WriteLine("""
			Commands (presence tokens are process-local, not ordinals):
			list | brief | wait | open TOKEN [PRE_MS [POST_MS]] | jobs | join
			pc CONNECTION CHANNEL PROGRAM | close CONNECTION
			stress TOKEN COUNT HOLD_MS | delay-remove MS
			hold-remove in|out | release-remove in|out
			stop in|out | stop | quit
			Output PC only targets a deliberately selected safe endpoint.
			quit or EOF stops and closes all ports; --smoke never opens/sends.
			""");
		while (true)
		{
			if (Environment.CurrentManagedThreadId != mainThread)
				throw new InvalidOperationException("Command interpreter left its main thread.");
			if (Console.ReadLine() is not string line)
				return 0;
			var parts = line.Split(' ', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
			if (parts.Length == 0)
				continue;
			trace.Log("command-input", new { command = parts[0] });
			try
			{
				static int Number(string s, int max) =>
					int.TryParse(s, out int n) && n >= 0 && n <= max ? n :
						throw new ArgumentException($"Expected integer in [0,{max}]: {s}");
				switch (parts)
				{
					case ["quit"]: return 0;
					case ["list"]: probe.List(); break;
					case ["brief"]: probe.Brief(); break;
					case ["wait"]: probe.WaitInventory().GetAwaiter().GetResult(); break;
					case ["jobs"]: probe.ListJobs(); break;
					case ["join"]: probe.Join().GetAwaiter().GetResult(); break;
					case ["open", var token, .. var delays] when delays.Length <= 2:
						probe.Open(long.Parse(token), delays.Length > 0 ? Number(delays[0], 30000) : 0,
							delays.Length > 1 ? Number(delays[1], 30000) : 0);
						break;
					case ["pc", var connection, var channel, var program]:
						probe.Send(long.Parse(connection), int.Parse(channel), int.Parse(program)); break;
					case ["close", var connection]:
						probe.Close(long.Parse(connection)); break;
					case ["stress", var token, var count, var hold]:
						probe.Stress(long.Parse(token), Number(count, 10000), Number(hold, 30000)); break;
					case ["delay-remove", var milliseconds]:
						probe.DelayRemove(Number(milliseconds, 30000)); break;
					case ["hold-remove", "in"]: probe.HoldRemove(Direction.In); break;
					case ["hold-remove", "out"]: probe.HoldRemove(Direction.Out); break;
					case ["release-remove", "in"]: probe.ReleaseRemove(Direction.In); break;
					case ["release-remove", "out"]: probe.ReleaseRemove(Direction.Out); break;
					case ["stop", "in"]: probe.StopDirection(Direction.In).GetAwaiter().GetResult(); break;
					case ["stop", "out"]: probe.StopDirection(Direction.Out).GetAwaiter().GetResult(); break;
					case ["stop"]: probe.Stop().GetAwaiter().GetResult(); break;
					default: throw new ArgumentException("Unknown command or wrong argument count.");
				}
			}
			catch (Exception ex) { trace.Error("command-error", ex); }
		}
	}
}
