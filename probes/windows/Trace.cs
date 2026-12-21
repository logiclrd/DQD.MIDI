using System.Diagnostics;
using System.Text.Json;

namespace DQD.MIDI.WindowsProbe;

internal sealed class Trace(Action<string> logOutput)
{
	private long sequence;

	JsonSerializerOptions _jsonOptions = new JsonSerializerOptions() { IndentCharacter = ' ', IndentSize = 2, WriteIndented = true };

	public void Log(string kind, object? data = null, long? ingress = null)
	{
		logOutput(
			JsonSerializer.Serialize(new
			{
				seq = ++sequence, tick = Stopwatch.GetTimestamp(), ingress,
				thread = Environment.CurrentManagedThreadId, kind, data
			},
			_jsonOptions));
	}

	public void Error(string kind, Exception error, object? context = null) =>
		Log(kind, new { context, type = error.GetType().FullName, hr = $"0x{error.HResult:X8}", error.Message });
}
