using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Channels;

namespace DQD.MIDI.WindowsProbe;

internal static class Program
{
	[DllImport("combase.dll")]
	private static extern int RoInitialize(uint initType);
	[DllImport("combase.dll")]
	private static extern void RoUninitialize();
	[DllImport("kernel32.dll")]
	private static extern int GetCurrentPackageFullName(ref uint length, IntPtr name);

	static readonly Lock _consoleSync = new Lock();
	static bool _interactiveConsole;
	static (int Row, int Column) _logCursorPosition = (1, 0);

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

		// Smoke and redirected sessions retain ordinary newline-delimited stdout.
		_interactiveConsole = args.Length == 0 && !Console.IsInputRedirected && !Console.IsOutputRedirected;
		if (_interactiveConsole)
		{
			Console.Clear();
			Console.SetCursorPosition(0, Console.BufferHeight - 1);
			_logCursorPosition.Row = Console.BufferHeight - 2;
		}

		uint length = 0;
		int package = GetCurrentPackageFullName(ref length, IntPtr.Zero);
		LogOutput($"Host: OS={Environment.OSVersion}; runtime={RuntimeInformation.FrameworkDescription}; " +
			$"process={RuntimeInformation.ProcessArchitecture}; OS arch={RuntimeInformation.OSArchitecture}; " +
			$"64bit={Environment.Is64BitProcess}; Stopwatch.Frequency={Stopwatch.Frequency}; " +
			$"package status={package} (15700=unpackaged, 122=package identity present)");
		if (package != 15700)
		{
			LogOutput("BLOCKED: probe requires confirmed absence of package identity.");
			return 2;
		}

		int hr = RoInitialize(1);
		LogOutput($"RoInitialize(MTA): 0x{hr:X8}");
		if (hr < 0)
			return 2;
		try
		{
			return Run(args).GetAwaiter().GetResult();
		}
		catch (Exception ex)
		{
			LogOutput(ex.ToString());
			return 2;
		}
		finally { RoUninitialize(); }
	}

	static readonly Channel<string> _consoleInput = Channel.CreateUnbounded<string>(
		new UnboundedChannelOptions { SingleReader = true, SingleWriter = true, AllowSynchronousContinuations = false });

	static void ConsoleInputThread(Trace trace)
	{
		trace.Log("command-reader-started");
		try
		{
			while (true)
			{
				// Never require a console screen buffer when stdin/stdout are redirected.
				string? line = _interactiveConsole ? ConsoleReadLine() : Console.ReadLine();
				if (line == null)
					break;
				_consoleInput.Writer.TryWrite(line);
			}
			_consoleInput.Writer.TryComplete();
		}
		catch (Exception ex)
		{
			_consoleInput.Writer.TryComplete(ex);
		}
	}

	public static string? ConsoleReadLine()
	{
		var buffer = new StringBuilder();

		while (true)
		{
			// Read the key without letting the console echo it automatically
			ConsoleKeyInfo keyInfo = Console.ReadKey(intercept: true);

			if (keyInfo.Key == ConsoleKey.Enter)
			{
				lock (_consoleSync)
				{
					Console.CursorLeft = 0;
					Console.Write(new string(' ', Console.BufferWidth - 1));
					Console.CursorLeft = 0;
				}

				return buffer.ToString();
			}

			if (keyInfo.Key == ConsoleKey.Backspace)
			{
				if (buffer.Length > 0)
				{
					buffer.Length--;

					lock (_consoleSync)
					{
						// Move cursor back, overwrite with space, move cursor back again
						if (buffer.Length >= Console.BufferWidth)
						{
							Console.CursorLeft = 0;
							Console.Write(buffer.ToString(buffer.Length - Console.BufferWidth + 1, Console.BufferWidth - 1));
						}
						else
							Console.Write("\b \b");
					}
				}
			}
			// Handle Ctrl+Z (Windows) or Ctrl+D (Unix) to mimic EOF returning null
			else if ((keyInfo.Modifiers == ConsoleModifiers.Control && keyInfo.Key == ConsoleKey.Z)
			      || (keyInfo.Modifiers == ConsoleModifiers.Control && keyInfo.Key == ConsoleKey.D))
			{
				return null;
			}
			// Ignore non-printable control characters (arrows, F-keys, Escape, etc.)
			else if (!char.IsControl(keyInfo.KeyChar))
			{
				buffer.Append(keyInfo.KeyChar);

				lock (_consoleSync)
				{
					if (buffer.Length < Console.BufferWidth)
						Console.Write(keyInfo.KeyChar);
					else
					{
						Console.CursorLeft = 0;
						Console.Write(buffer.ToString(buffer.Length - Console.BufferWidth + 1, Console.BufferWidth - 1));
					}
				}
			}
		}
	}

	static void LogOutput(string text)
	{
		if (!_interactiveConsole)
		{
			Console.WriteLine(text);
			return;
		}
		lock (_consoleSync)
		{
			(int Row, int Column) savedInputCursorPosition = (Console.CursorTop, Console.CursorLeft);

			Console.SetCursorPosition(_logCursorPosition.Column, _logCursorPosition.Row);
			Console.Write("\x1B[0;{0}r", Console.BufferHeight - 2);
			Console.WriteLine(text);
			_logCursorPosition = (Console.CursorTop, Console.CursorLeft);
			Console.Write("\x1B[r");

			Console.SetCursorPosition(savedInputCursorPosition.Column, savedInputCursorPosition.Row);
		}
	}

	private static async Task<int> Run(string[] args)
	{
		int mainThread = Environment.CurrentManagedThreadId;
		bool smoke = args is ["--smoke"];
		if (args.Length != 0 && !smoke)
			throw new ArgumentException("Use no arguments, --smoke, or --self-test.");

		await using var trace = new Trace(LogOutput, indented: _interactiveConsole);

		await using var probe = new Probe(trace);
		probe.Start();
		if (smoke)
		{
			bool ready = await probe.WaitInventory();
			await probe.Stop();
			return ready && !probe.Failed ? 0 : 1;
		}

		new Thread(() => ConsoleInputThread(trace)) { IsBackground = true }.Start();

		return await RunCommands(probe, trace, mainThread);
	}

	// The blocking input reader only feeds the channel; this interpreter never
	// waits synchronously for async jobs or performs console I/O on completion threads.
	private static async Task<int> RunCommands(Probe probe, Trace trace, int mainThread)
	{
		trace.Log("command-loop-started", new { mainThread });
		trace.WriteText("""
			Commands (presence tokens are process-local, not ordinals):
			list | brief | wait | open TOKEN [PRE_MS [POST_MS]] | jobs | join
			pc CONNECTION CHANNEL PROGRAM | close CONNECTION
			stress TOKEN COUNT HOLD_MS | delay-remove MS
			hold-remove in|out | release-remove in|out
			stop in|out | stop | quit
			Output PC only targets a deliberately selected safe endpoint.
			quit or EOF stops and closes all ports; --smoke never opens/sends.
			""");

		await foreach (string line in _consoleInput.Reader.ReadAllAsync())
		{
			// Do not execute the next command inline on a prior native completion thread.
			await Task.Yield();
			if (_interactiveConsole)
				trace.WriteText("> " + line);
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
					case ["wait"]: await probe.WaitInventory(); break;
					case ["jobs"]: probe.ListJobs(); break;
					case ["join"]: await probe.Join(); break;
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
					case ["stop", "in"]: await probe.StopDirection(Direction.In); break;
					case ["stop", "out"]: await probe.StopDirection(Direction.Out); break;
					case ["stop"]: await probe.Stop(); break;
					default: throw new ArgumentException("Unknown command or wrong argument count.");
				}
			}
			catch (Exception ex) { trace.Error("command-error", ex); }
		}

		return 0;
	}
}
