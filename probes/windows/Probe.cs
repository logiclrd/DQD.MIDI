using System.Diagnostics;
using Windows.Devices.Enumeration;
using Windows.Devices.Midi;
using Windows.Foundation;
using Windows.Security.Cryptography;
using Windows.Storage.Streams;

namespace DQD.MIDI.WindowsProbe;

internal sealed class Probe(Trace trace) : IAsyncDisposable
{
	private sealed class Watch(Direction direction)
	{
		public Direction Direction { get; } = direction;
		public DeviceWatcher? Native;
		public readonly TaskCompletionSource<bool> Ready = new(TaskCreationOptions.RunContinuationsAsynchronously);
		public readonly TaskCompletionSource<bool> Stopped = new(TaskCreationOptions.RunContinuationsAsynchronously);
		public TypedEventHandler<DeviceWatcher, DeviceInformation>? Added;
		public TypedEventHandler<DeviceWatcher, DeviceInformationUpdate>? Updated, Removed;
		public TypedEventHandler<DeviceWatcher, object>? Completed, Ended;
		public bool StopRequested;
		public readonly RemovalHold RemovalHold = new();
	}

	private sealed class Connection(ConnectionState state)
	{
		public ConnectionState State { get; } = state;
		// Never held by an OS callback. Serializes explicit native send/close.
		public readonly object NativeGate = new();
		public MidiInPort? Input;
		public IMidiOutPort? Output;
		public TypedEventHandler<MidiInPort, MidiMessageReceivedEventArgs>? Handler;
		public bool Disposed;
	}

	private readonly object gate = new();
	private readonly Inventory inventory = new();
	private readonly Dictionary<(Direction, string), DeviceInformation> devices = new();
	private readonly Dictionary<long, Connection> connections = new();
	private readonly Watch[] watches = [new(Direction.In), new(Direction.Out)];
	private readonly List<Task> jobs = new();
	private long nextConnection, nextAttempt;
	private int removeDelay;
	private int failure;
	public bool Failed => Volatile.Read(ref failure) != 0;
	private bool stopping;

	private void Fail() => Interlocked.Exchange(ref failure, 1);

	public void Start()
	{
		foreach (var w in watches)
		{
			try
			{
				string selector = w.Direction == Direction.In
					? MidiInPort.GetDeviceSelector() : MidiOutPort.GetDeviceSelector();
				trace.Log("selector", new { w.Direction, selector });
				var native = DeviceInformation.CreateWatcher(selector,
					["System.Devices.InterfaceEnabled", "System.Devices.ContainerId",
						"System.Devices.DeviceInstanceId", "System.Devices.InterfaceClassGuid"]);
				w.Native = native;
				w.Added = (_, d) => WatchCallback(w, "Added", () => Added(w, d));
				w.Updated = (_, d) => WatchCallback(w, "Updated", () => Updated(w, d));
				w.Removed = (_, d) => WatchCallback(w, "Removed", () => Removed(w, d));
				w.Completed = (_, _) => WatchCallback(w, "EnumerationCompleted", () =>
				{
					lock (gate)
					{
						int count = devices.Keys.Count(k => k.Item1 == w.Direction);
						bool valid = !inventory.IsStopped(w.Direction);
						trace.Log("enumeration-completed", new { w.Direction, count, valid });
						w.Ready.TrySetResult(valid);
					}
				});
				w.Ended = (sender, _) => WatchCallback(w, "Stopped", () =>
				{
					var status = sender.Status;
					lock (gate)
					{
						trace.Log("watcher-stopped", new { w.Direction, status = status.ToString(), w.StopRequested });
						if (!w.StopRequested || status == DeviceWatcherStatus.Aborted)
							Fail();
						InvalidateDirection(w.Direction, $"watcher-{status}");
						w.Ready.TrySetResult(false);
						w.Stopped.TrySetResult(status == DeviceWatcherStatus.Stopped);
					}
				});
				native.Added += w.Added;
				native.Updated += w.Updated;
				native.Removed += w.Removed;
				native.EnumerationCompleted += w.Completed;
				native.Stopped += w.Ended;
				native.Start();
				trace.Log("watcher-start-returned", new { w.Direction, status = native.Status.ToString() });
			}
			catch (Exception ex)
			{
				Fail();
				trace.Error("watcher-init/start-failed", ex, w.Direction);
				lock (gate)
				{
					InvalidateDirection(w.Direction, "watcher-init/start-failed");
					w.Ready.TrySetResult(false);
				}
			}
		}
	}

	private void WatchCallback(Watch w, string kind, Action body)
	{
		long tick = Stopwatch.GetTimestamp();
		try
		{
			trace.Log("watcher-ingress", new { w.Direction, kind }, tick);
			body();
		}
		catch (Exception ex)
		{
			Fail();
			trace.Error("watcher-callback-error", ex, new { w.Direction, kind });
			lock (gate)
			{
				InvalidateDirection(w.Direction, "watcher-callback-error");
				w.Ready.TrySetResult(false);
				if (kind == "Stopped")
					w.Stopped.TrySetResult(false);
			}
		}
	}

	private static object Snapshot(DeviceInformation d) => new
	{
		d.Id, d.Name, d.IsEnabled, d.IsDefault,
		properties = d.Properties.ToDictionary(p => p.Key, p => p.Value?.ToString())
	};

	private void Added(Watch w, DeviceInformation d)
	{
		lock (gate)
		{
			if (inventory.IsStopped(w.Direction))
			{
				trace.Log("ignored-added-after-stop", new { w.Direction, d.Id });
				return;
			}
			// An unexpected duplicate Add is ambiguous: retire the old token.
			Invalidate(w.Direction, d.Id, "duplicate-add");
			devices[(w.Direction, d.Id)] = d;
			var presence = d.IsEnabled ? inventory.Add(w.Direction, d.Id) : null;
			trace.Log("added", new { w.Direction, token = presence?.Token, device = Snapshot(d) });
		}
	}

	private void Updated(Watch w, DeviceInformationUpdate update)
	{
		lock (gate)
		{
			if (inventory.IsStopped(w.Direction) || !devices.TryGetValue((w.Direction, update.Id), out var d))
			{
				trace.Log("unmatched-update", new { w.Direction, update.Id });
				return;
			}

			d.Update(update);
			if (!d.IsEnabled)
				Invalidate(w.Direction, update.Id, "disabled");
			var p = inventory.Find(w.Direction, update.Id);
			if (d.IsEnabled && p == null)
				p = inventory.Add(w.Direction, update.Id);
			trace.Log("updated", new
			{
				w.Direction, token = p?.Token, device = Snapshot(d),
				changes = update.Properties.ToDictionary(p => p.Key, p => p.Value?.ToString())
			});
		}
	}

	private void Removed(Watch w, DeviceInformationUpdate update)
	{
		// Explicit fault injection only; normal mode is zero. Never use delay to claim safety.
		if (w.RemovalHold.Capture() is Task held)
		{
			trace.Log("synthetic-remove-held", new { w.Direction, update.Id });
			// Do not hold the state lock while waiting. CLI and other watcher stay usable.
			held.GetAwaiter().GetResult();
			trace.Log("synthetic-remove-resumed", new { w.Direction, update.Id });
		}
		else
		{
			int delay = Volatile.Read(ref removeDelay);
			if (delay > 0)
			{
				trace.Log("synthetic-remove-delay", new { w.Direction, update.Id, delay });
				Thread.Sleep(delay);
			}
		}

		lock (gate)
		{
			var p = inventory.Find(w.Direction, update.Id);
			trace.Log("removed", new { w.Direction, update.Id, token = p?.Token });
			Invalidate(w.Direction, update.Id, "removed");
			devices.Remove((w.Direction, update.Id));
		}
	}

	private void Invalidate(Direction direction, string id, string reason)
	{
		inventory.Remove(direction, id);
		foreach (var c in connections.Values.Where(c => c.State.Presence.Direction == direction &&
			c.State.Presence.Id == id))
			End(c, reason);
	}

	private void InvalidateDirection(Direction direction, string reason)
	{
		inventory.Stop(direction);
		foreach (var key in devices.Keys.Where(k => k.Item1 == direction).ToArray())
			devices.Remove(key);
		foreach (var c in connections.Values.Where(c => c.State.Presence.Direction == direction))
			End(c, reason);
	}

	private void End(Connection c, string reason)
	{
		if (c.State.End(reason))
			trace.Log("terminal", new { connection = c.State.Id, reason, lastSequence = c.State.Sequence });
	}

	public async Task<bool> WaitInventory()
	{
		try
		{
			var results = await Task.WhenAll(watches.Select(w => w.Ready.Task)).WaitAsync(TimeSpan.FromSeconds(20));
			trace.Log("inventory-result", new { input = results[0], output = results[1] });
			return results.All(r => r);
		}
		catch (TimeoutException ex)
		{
			Fail();
			trace.Error("inventory-timeout", ex);
			return false;
		}
	}

	public void List()
	{
		lock (gate)
		{
			foreach (var (key, d) in devices)
				trace.Log("inventory-entry", new { direction = key.Item1,
					token = inventory.Find(key.Item1, key.Item2)?.Token, device = Snapshot(d) });
			foreach (var c in connections.Values)
				trace.Log("connection-entry", new { connection = c.State.Id, c.State.Presence,
					c.State.Terminal, c.State.Sequence, c.Disposed });
			trace.Log("list-end", new { devices = devices.Count, connections = connections.Count,
				inStopped = inventory.IsStopped(Direction.In), outStopped = inventory.IsStopped(Direction.Out) });
		}
	}

	public void Brief()
	{
		lock (gate)
		{
			foreach (var (key, d) in devices)
				trace.Log("port", new { direction = key.Item1.ToString(),
					token = inventory.Find(key.Item1, key.Item2)?.Token, d.Name, d.Id });
			foreach (var c in connections.Values.Where(c => c.State.Live(inventory)))
				trace.Log("live-connection", new { connection = c.State.Id,
					token = c.State.Presence.Token, direction = c.State.Presence.Direction.ToString() });
			trace.Log("brief-end");
		}
	}

	public void HoldRemove(Direction direction)
	{
		var w = watches.Single(w => w.Direction == direction);
		lock (gate)
		{
			if (stopping || inventory.IsStopped(direction))
				throw new InvalidOperationException("Cannot hold removal on a stopped watcher.");
			if (!w.RemovalHold.Arm())
				throw new InvalidOperationException("Removal is already held for that direction.");
			trace.Log("synthetic-remove-hold-armed", direction);
		}
	}

	public void ReleaseRemove(Direction direction)
	{
		var w = watches.Single(w => w.Direction == direction);
		lock (gate)
			ReleaseRemove(w, "explicit");
	}

	// Called under the state lock; never wait on the callback here.
	private void ReleaseRemove(Watch w, string reason)
	{
		bool armed = w.RemovalHold.Capture() != null;
		trace.Log("synthetic-remove-hold-release-request", new { w.Direction, reason, armed });
		w.RemovalHold.Release();
	}

	public void DelayRemove(int milliseconds)
	{
		Volatile.Write(ref removeDelay, milliseconds);
		trace.Log("synthetic-remove-delay-setting", milliseconds);
	}

	public void Open(long token, int preDelay, int postDelay)
	{
		Presence? selection = Select(token);
		if (selection == null)
			return;
		jobs.Add(Task.Run(() => OpenCore(selection, preDelay, postDelay)));
	}

	private Presence? Select(long token)
	{
		lock (gate)
		{
			var selection = stopping ? null : inventory.Select(token);
			trace.Log(selection == null ? "selection-rejected" : "selected",
				new { token, selection });
			return selection;
		}
	}

	private async Task<Connection?> OpenCore(Presence p, int preDelay, int postDelay)
	{
		long attempt = Interlocked.Increment(ref nextAttempt);
		MidiInPort? input = null;
		IMidiOutPort? output = null;
		Connection? c = null;
		bool published = false;
		try
		{
			trace.Log("open-attempt", new { attempt, p, preDelay, postDelay });
			if (preDelay > 0)
				await Task.Delay(preDelay);

			lock (gate)
			{
				if (stopping || !inventory.IsCurrent(p))
				{
					trace.Log("open-rejected-before-native", new { attempt, p });
					return null;
				}
				trace.Log("open-native-call", new { attempt, p });
			}

			// No native call while holding the state lock: the watcher must be able to invalidate.
			// There is inherently a window between the local check and the native lookup.
			if (p.Direction == Direction.In)
				input = await MidiInPort.FromIdAsync(p.Id);
			else
				output = await MidiOutPort.FromIdAsync(p.Id);

			long resultTick = Stopwatch.GetTimestamp();
			string? returnedId = input?.DeviceId ?? output?.DeviceId;
			trace.Log("open-native-result", new { attempt, p, returnedId, nullPort = input == null && output == null }, resultTick);
			if (returnedId == null)
				return null;
			if (postDelay > 0)
				await Task.Delay(postDelay);
			if (!String.Equals(returnedId, p.Id, StringComparison.Ordinal))
			{
				trace.Log("open-native-id-mismatch", new { attempt, p, returnedId });
				return null;
			}

			c = new Connection(new ConnectionState(Interlocked.Increment(ref nextConnection), p))
			{
				Input = input, Output = output
			};
			if (input != null)
			{
				Connection captured = c;
				c.Handler = (_, args) => Received(captured, args);
				input.MessageReceived += c.Handler;
			}

			lock (gate)
			{
				if (stopping || !inventory.IsCurrent(p))
				{
					trace.Log("open-rejected-after-native", new { attempt, p, returnedId, candidate = c.State.Id });
					End(c, "unpublished");
					return null;
				}

				connections.Add(c.State.Id, c);
				published = true;
				trace.Log("open-published", new { attempt, connection = c.State.Id, p, returnedId });
				return c;
			}
		}
		catch (Exception ex)
		{
			trace.Error("open-native/registration-failed", ex, new { attempt, p });
			return null;
		}
		finally
		{
			if (!published)
			{
				if (c != null)
				{
					lock (gate) End(c, "unpublished");
					DisposeNative(c);
				}
				else
				{
					try { input?.Dispose(); } catch (Exception ex) { Fail(); trace.Error("candidate-dispose-error", ex); }
					try { output?.Dispose(); } catch (Exception ex) { Fail(); trace.Error("candidate-dispose-error", ex); }
				}
				trace.Log("open-not-published", new { attempt });
			}
		}
	}

	private void Received(Connection c, MidiMessageReceivedEventArgs args)
	{
		long ingress = Stopwatch.GetTimestamp();
		try
		{
			lock (gate)
			{
				if (!connections.ContainsKey(c.State.Id) || !c.State.Live(inventory))
				{
					trace.Log("suppressed-receive", new { connection = c.State.Id, c.State.Terminal }, ingress);
					return;
				}

				var message = args.Message;
				var buffer = message.RawData;
				// SysEx etc. are outside the probe scope. Do not allocate entire large buffers.
				if (buffer.Length is not (2 or 3))
				{
					trace.Log("non-channel-voice", new { connection = c.State.Id, buffer.Length }, ingress);
					return;
				}
				var bytes = new byte[(int)buffer.Length];
				using (var reader = DataReader.FromBuffer(buffer))
					reader.ReadBytes(bytes);
				// Immutable hex snapshot; no WinRT object/borrowed buffer leaves this callback.
				string hex = Convert.ToHexString(bytes);
				if (!MidiBytes.IsChannelVoice(bytes))
				{
					trace.Log("non-channel-voice", new { connection = c.State.Id, hex }, ingress);
					return;
				}
				long? messageSequence = c.State.Receive(inventory);
				trace.Log("receive", new { connection = c.State.Id, sequence = messageSequence,
					hex, nativeRelativeTicks = message.Timestamp.Ticks }, ingress);
			}
		}
		catch (Exception ex)
		{
			trace.Error("receive-error", ex, c.State.Id);
			lock (gate) End(c, "receive-error");
		}
	}

	public void Send(long id, int channel, int program)
	{
		byte[] bytes = MidiBytes.ProgramChange(channel, program); // validate before calling any native API
		Connection? c;
		lock (gate) c = connections.GetValueOrDefault(id);
		if (c == null)
		{
			trace.Log("send-rejected", new { id, reason = "unknown-connection" });
			return;
		}

		lock (c.NativeGate)
		{
			lock (gate)
			{
				if (stopping || !c.State.Live(inventory) || c.Output == null)
				{
					trace.Log("send-rejected", new { id, reason = c.State.Terminal ?? "not-live-output" });
					return;
				}
				trace.Log("send-native-call", new { connection = id, hex = Convert.ToHexString(bytes) });
			}
			try
			{
				c.Output.SendBuffer(CryptographicBuffer.CreateFromByteArray(bytes));
				lock (gate)
				{
					bool current = !stopping && c.State.Live(inventory);
					trace.Log(current ? "send-api-accepted" : "send-raced-terminal",
						new { connection = id, hex = Convert.ToHexString(bytes), current,
							nativeReturnedNormally = true, deliveryProven = false });
				}
			}
			catch (Exception ex)
			{
				trace.Error("send-native-failed", ex, id);
				lock (gate) End(c, "send-native-failed");
			}
		}
	}

	public void Close(long id)
	{
		Connection? c;
		lock (gate) c = connections.GetValueOrDefault(id);
		if (c == null)
		{
			trace.Log("close-rejected", id);
			return;
		}
		Close(c);
	}

	private void Close(Connection c)
	{
		lock (c.NativeGate)
		{
			lock (gate) End(c, "closed");
			DisposeNative(c);
			trace.Log(c.Disposed ? "close-completed" : "close-failed", c.State.Id);
		}
	}

	private void DisposeNative(Connection c)
	{
		if (c.Disposed)
			return;
		bool success = true;
		// No state lock while unregistering/closing. A callback racing close sees terminal.
		if (c.Input != null && c.Handler != null)
		{
			try { c.Input.MessageReceived -= c.Handler; }
			catch (Exception ex) { success = false; Fail(); trace.Error("unsubscribe-error", ex, c.State.Id); }
		}
		try { c.Input?.Dispose(); }
		catch (Exception ex) { success = false; Fail(); trace.Error("input-dispose-error", ex, c.State.Id); }
		try { c.Output?.Dispose(); }
		catch (Exception ex) { success = false; Fail(); trace.Error("output-dispose-error", ex, c.State.Id); }
		lock (gate)
		{
			c.Disposed = success;
			if (success)
			{
				c.Input = null;
				c.Output = null;
				c.Handler = null;
			}
		}
		trace.Log("native-dispose-result", new { connection = c.State.Id, success });
	}

	public void Stress(long token, int count, int hold)
	{
		var selection = Select(token);
		if (selection == null || count <= 0 || selection.Direction != Direction.In)
			throw new ArgumentException("Stress requires a current input token and positive cycle count.");

		jobs.Add(Task.Run(async () =>
		{
			long started = Stopwatch.GetTimestamp();
			int completed = 0;
			for (; completed < count; ++completed)
			{
				var c = await OpenCore(selection, 0, 0);
				if (c == null)
					break;
				await Task.Delay(hold);
				Close(c);
				lock (gate)
					if (!c.Disposed || c.State.Terminal != "closed")
						break;
			}
			trace.Log("stress-result", new { token, requested = count, completed,
				elapsedMs = Stopwatch.GetElapsedTime(started).TotalMilliseconds });
		}));
	}

	public void ListJobs() => trace.Log("jobs", new { total = jobs.Count, pending = jobs.Count(j => !j.IsCompleted) });
	public async Task Join()
	{
		await Task.WhenAll(jobs);
		ListJobs();
	}

	public async Task StopDirection(Direction direction)
	{
		var w = watches.Single(w => w.Direction == direction);
		lock (gate)
		{
			if (w.StopRequested)
				return;
			w.StopRequested = true;
			InvalidateDirection(direction, "watcher-stop-request");
			w.Ready.TrySetResult(false);
			trace.Log("watcher-stop-request", direction);
			// Never leave an artificially blocked callback waiting for Stopped.
			if (w.RemovalHold.Capture() != null)
				ReleaseRemove(w, "watcher-stop");
		}

		var native = w.Native;
		if (native != null)
		{
			try
			{
				var status = native.Status;
				if (status is DeviceWatcherStatus.Started or DeviceWatcherStatus.EnumerationCompleted)
					native.Stop();
				if (status != DeviceWatcherStatus.Created)
				{
					bool stopped = await w.Stopped.Task.WaitAsync(TimeSpan.FromSeconds(20));
					trace.Log("watcher-stop-result", new { direction, stopped });
				}
			}
			catch (Exception ex)
			{
				Fail();
				trace.Error("watcher-stop-failed", ex, direction);
			}
			finally
			{
				try
				{
					native.Added -= w.Added;
					native.Updated -= w.Updated;
					native.Removed -= w.Removed;
					native.EnumerationCompleted -= w.Completed;
					native.Stopped -= w.Ended;
				}
				catch (Exception ex) { Fail(); trace.Error("watcher-unsubscribe-error", ex, direction); }
			}
		}

		Connection[] retired;
		lock (gate) retired = connections.Values.Where(c => c.State.Presence.Direction == direction).ToArray();
		foreach (var c in retired)
			Close(c);
	}

	public async Task Stop()
	{
		lock (gate)
		{
			if (stopping)
				return;
			stopping = true;
			foreach (var w in watches)
				InvalidateDirection(w.Direction, "context-stop");
			trace.Log("context-stop-request");
		}
		await Task.WhenAll(watches.Select(w => StopDirection(w.Direction)));
		// Deliberately await pending async opens; they must dispose unpublished native ports.
		// A hung native operation is a qualification failure (CI has a process timeout).
		await Join();
		trace.Log("context-stop-completed", new { failed = Failed });
	}

	public async ValueTask DisposeAsync() => await Stop();
}
