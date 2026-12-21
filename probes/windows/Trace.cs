using System.Diagnostics;
using System.Text.Json;
using System.Threading.Channels;

namespace DQD.MIDI.WindowsProbe;

// Diagnostic only: one buffered writer avoids console I/O on OS callback threads.
// Unbounded trace, not a model for production real-time delivery.
internal sealed class Trace : IAsyncDisposable
{
	private readonly object gate = new();
	private readonly Channel<string> lines = Channel.CreateUnbounded<string>(
		new UnboundedChannelOptions { SingleReader = true, AllowSynchronousContinuations = false });
	private readonly Task writer;
	private readonly JsonSerializerOptions jsonOptions;
	private long sequence;

	public Trace(Action<string> logOutput, bool indented)
	{
		jsonOptions = new JsonSerializerOptions { WriteIndented = indented };
		writer = Task.Run(async () =>
		{
			await foreach (var line in lines.Reader.ReadAllAsync())
				logOutput(line);
		});
	}

	public void Log(string kind, object? data = null, long? ingress = null)
	{
		lock (gate)
		{
			lines.Writer.TryWrite(JsonSerializer.Serialize(new
			{
				seq = ++sequence, tick = Stopwatch.GetTimestamp(), ingress,
				thread = Environment.CurrentManagedThreadId, kind, data
			}, jsonOptions));
		}
	}

	public void WriteText(string text)
	{
		lock (gate)
			lines.Writer.TryWrite(text);
	}

	public void Error(string kind, Exception error, object? context = null) =>
		Log(kind, new { context, type = error.GetType().FullName, hr = $"0x{error.HResult:X8}", error.Message });

	public async ValueTask DisposeAsync()
	{
		lines.Writer.TryComplete();
		await writer;
	}
}
