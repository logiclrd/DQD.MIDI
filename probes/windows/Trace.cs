using System.Diagnostics;
using System.Text.Json;
using System.Threading.Channels;

namespace DQD.MIDI.WindowsProbe;

// Diagnostic only: a single writer avoids console I/O on OS callback threads.
// Unbounded trace, not a model for production real-time delivery.
internal sealed class Trace : IAsyncDisposable
{
	private readonly object gate = new();
	private readonly Channel<string> lines = Channel.CreateUnbounded<string>(
		new UnboundedChannelOptions { SingleReader = true });
	private readonly Task writer;
	private long sequence;

	public Trace() => writer = Task.Run(async () =>
	{
		await foreach (var line in lines.Reader.ReadAllAsync())
			Console.WriteLine(line);
	});

	public void Log(string kind, object? data = null, long? ingress = null)
	{
		lock (gate)
		{
			lines.Writer.TryWrite(JsonSerializer.Serialize(new
			{
				seq = ++sequence, tick = Stopwatch.GetTimestamp(), ingress,
				thread = Environment.CurrentManagedThreadId, kind, data
			}));
		}
	}

	public void Error(string kind, Exception error, object? context = null) =>
		Log(kind, new { context, type = error.GetType().FullName, hr = $"0x{error.HResult:X8}", error.Message });

	public async ValueTask DisposeAsync()
	{
		lines.Writer.TryComplete();
		await writer;
	}
}
