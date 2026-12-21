namespace DQD.MIDI;

/// <summary>An exact MIDI 1.0 channel voice message; default is not valid.</summary>
public readonly record struct MidiMessage
{
    public byte Status { get; }
    public byte Data1 { get; }
    public byte Data2 { get; }
    public int Length { get; }
    public int Channel => IsValid ? Status & 15 : throw new InvalidOperationException("Uninitialized MIDI message.");
    public bool IsValid => Length == ExpectedLength(Status) && Length != 0 &&
        Data1 < 128 && Data2 < 128 && (Length == 3 || Data2 == 0);
    private static int ExpectedLength(byte status) => status is < 0x80 or >= 0xf0 ? 0 :
        (status & 0xf0) is 0xc0 or 0xd0 ? 2 : 3;
    public MidiMessage(byte status, byte data1)
    {
        if (ExpectedLength(status) != 2 || data1 >= 128) throw new ArgumentException("Invalid two-byte channel message.");
        Status = status; Data1 = data1; Data2 = 0; Length = 2;
    }
    public MidiMessage(byte status, byte data1, byte data2)
    {
        if (ExpectedLength(status) != 3 || data1 >= 128 || data2 >= 128) throw new ArgumentException("Invalid three-byte channel message.");
        Status = status; Data1 = data1; Data2 = data2; Length = 3;
    }
    public static MidiMessage FromBytes(ReadOnlySpan<byte> data) => data.Length switch
    {
        2 => new(data[0], data[1]),
        3 => new(data[0], data[1], data[2]),
        _ => throw new ArgumentException("Invalid channel-message length.")
    };
    public void CopyTo(Span<byte> target)
    {
        if (!IsValid) throw new InvalidOperationException("Uninitialized MIDI message.");
        if (target.Length < Length) throw new ArgumentException("Destination too short.");
        target[0] = Status; target[1] = Data1;
        if (Length == 3) target[2] = Data2;
    }
}
