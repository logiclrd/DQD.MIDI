namespace DQD.MIDI.WindowsProbe;

// Probe-only state. Every access is serialized by the caller's state lock.
internal enum Direction { In, Out }

internal sealed record Presence(long Token, Direction Direction, string Id);

internal sealed class Inventory
{
	private readonly Dictionary<(Direction, string), Presence> current = new();
	private long nextToken;
	private readonly HashSet<Direction> stopped = new();

	public Presence? Add(Direction direction, string id)
	{
		if (stopped.Contains(direction))
			return null;

		var presence = new Presence(++nextToken, direction, id);
		current[(direction, id)] = presence;
		return presence;
	}

	public Presence? Find(Direction direction, string id) =>
		current.GetValueOrDefault((direction, id));

	public Presence? Select(long token) =>
		current.Values.FirstOrDefault(p => p.Token == token);

	public bool IsCurrent(Presence p) =>
		!stopped.Contains(p.Direction) && Find(p.Direction, p.Id) == p;

	public void Remove(Direction direction, string id) => current.Remove((direction, id));

	public void Stop(Direction direction)
	{
		stopped.Add(direction);
		foreach (var key in current.Keys.Where(k => k.Item1 == direction).ToArray())
			current.Remove(key);
	}

	public bool IsStopped(Direction direction) => stopped.Contains(direction);
}

internal sealed class ConnectionState(long id, Presence presence)
{
	public long Id { get; } = id;
	public Presence Presence { get; } = presence;
	public string? Terminal { get; private set; }
	public long Sequence { get; private set; }

	public bool End(string reason)
	{
		if (Terminal != null)
			return false;
		Terminal = reason;
		return true;
	}

	public bool Live(Inventory inventory) => Terminal == null && inventory.IsCurrent(Presence);

	public long? Receive(Inventory inventory) => Live(inventory) ? ++Sequence : null;
}

// Probe-only, deliberately blocks a Removed callback before state mutation.
// Capture a single hold epoch so releasing and rearming cannot strand an earlier waiter.
internal sealed class RemovalHold
{
	private readonly object gate = new();
	private TaskCompletionSource<bool>? release;

	public bool Arm()
	{
		lock (gate)
		{
			if (release != null)
				return false;
			release = new(TaskCreationOptions.RunContinuationsAsynchronously);
			return true;
		}
	}

	public Task? Capture()
	{
		lock (gate) return release?.Task;
	}

	public bool Release()
	{
		lock (gate)
		{
			if (release == null)
				return false;
			release.TrySetResult(true);
			release = null;
			return true;
		}
	}
}

internal static class MidiBytes
{
	public static byte[] ProgramChange(int channel, int program)
	{
		if (channel is < 0 or > 15)
			throw new ArgumentOutOfRangeException(nameof(channel));
		if (program is < 0 or > 127)
			throw new ArgumentOutOfRangeException(nameof(program));
		return [(byte)(0xC0 | channel), (byte)program];
	}

	public static bool IsChannelVoice(ReadOnlySpan<byte> data)
	{
		if (data.Length == 0 || data[0] is < 0x80 or >= 0xF0)
			return false;
		int expected = (data[0] & 0xF0) is 0xC0 or 0xD0 ? 2 : 3;
		if (data.Length != expected)
			return false;
		foreach (byte b in data[1..])
			if (b >= 128)
				return false;
		return true;
	}
}

internal static class SelfTests
{
	public static void Run()
	{
		static void Check(bool condition, string message)
		{
			if (!condition)
				throw new InvalidOperationException(message);
		}

		var hold = new RemovalHold();
		Check(hold.Capture() == null && !hold.Release(), "initially unarmed removal hold");
		Check(hold.Arm() && !hold.Arm(), "one removal hold epoch");
		var held = hold.Capture()!;
		Check(!held.IsCompleted && hold.Capture() == held, "callbacks capture same hold epoch");
		Check(hold.Release() && held.IsCompletedSuccessfully && hold.Capture() == null,
			"release completes the captured epoch");
		Check(hold.Arm(), "rearm after release");
		var rearmed = hold.Capture()!;
		Check(rearmed != held && !rearmed.IsCompleted && held.IsCompletedSuccessfully,
			"rearm cannot strand a released callback");
		Check(hold.Release() && rearmed.IsCompletedSuccessfully && !hold.Release(),
			"repeat release is safe");

		var inventory = new Inventory();
		var a = inventory.Add(Direction.In, "same")!;
		var b = inventory.Add(Direction.Out, "same")!;
		var other = inventory.Add(Direction.In, "other")!;
		inventory.Remove(Direction.In, other.Id);
		Check(inventory.IsCurrent(a) && inventory.IsCurrent(b), "independent directions/unrelated removal");
		var old = new ConnectionState(1, a);
		Check(old.Receive(inventory) == 1 && old.Receive(inventory) == 2, "distinct receive sequence");
		inventory.Remove(a.Direction, a.Id);
		Check(old.Receive(inventory) == null && inventory.Select(a.Token) == null, "stale receive/select");
		var replacement = inventory.Add(a.Direction, a.Id)!;
		Check(replacement.Token != a.Token && !inventory.IsCurrent(a), "same-ID reappearance");
		Check(old.End("lost") && !old.End("closed") && old.Terminal == "lost", "single terminal");
		var fresh = new ConnectionState(2, replacement);
		Check(fresh.Receive(inventory) == 1 && fresh.Id != old.Id, "fresh connection");
		Check(fresh.End("closed") && fresh.Receive(inventory) == null, "closed message guard");
		inventory.Stop(Direction.In);
		Check(inventory.Add(Direction.In, "same") == null && !inventory.IsCurrent(replacement) &&
			inventory.IsCurrent(b), "direction stop");
		for (int channel = 0; channel < 16; ++channel)
			for (int program = 0; program < 128; ++program)
			{
				var bytes = MidiBytes.ProgramChange(channel, program);
				Check(bytes.Length == 2 && bytes[0] == (0xC0 | channel) &&
					bytes[1] == program && MidiBytes.IsChannelVoice(bytes), "Program Change encoding");
			}
		foreach (var (channel, program) in new[] { (-1, 0), (16, 0), (0, -1), (0, 128) })
		{
			try
			{
				MidiBytes.ProgramChange(channel, program);
				throw new InvalidOperationException("invalid Program Change accepted");
			}
			catch (ArgumentOutOfRangeException) { }
		}
		for (int family = 8; family <= 14; ++family)
			for (int channel = 0; channel < 16; ++channel)
			{
				byte status = (byte)(family * 16 + channel);
				Check(MidiBytes.IsChannelVoice(family is 12 or 13
					? [status, 0x7F] : [status, 0x12, 0x00]), "channel voice family");
			}
		Check(!MidiBytes.IsChannelVoice([]) && !MidiBytes.IsChannelVoice([0xC0, 0, 0]) &&
			!MidiBytes.IsChannelVoice([0x90, 0x80, 0]) && !MidiBytes.IsChannelVoice([0xF8]) &&
			!MidiBytes.IsChannelVoice([0x90, 0]), "invalid or out-of-scope messages");
		Console.WriteLine("PASS: probe state guards and exact MIDI validation (not a WinRT test)");
	}
}
