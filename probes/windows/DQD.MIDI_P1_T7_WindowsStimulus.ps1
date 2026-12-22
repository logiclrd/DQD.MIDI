
param([string] $PortName)
$ErrorActionPreference = 'Stop'

if (-not ('DqdP1Stimulus' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;

public static class DqdP1Stimulus
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct Caps
    {
        public ushort Manufacturer, Product;
        public uint DriverVersion;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string Name;
        public ushort Technology, Voices, Notes, ChannelMask;
        public uint Support;
    }

    [DllImport("winmm.dll")]
    private static extern uint midiOutGetNumDevs();

    [DllImport("winmm.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern uint midiOutGetDevCapsW(
        UIntPtr id, out Caps caps, uint size);

    [DllImport("winmm.dll")]
    private static extern uint midiOutOpen(
        out IntPtr handle, uint id,
        IntPtr callback, IntPtr instance, uint flags);

    [DllImport("winmm.dll")]
    private static extern uint midiOutShortMsg(
        IntPtr handle, uint message);

    [DllImport("winmm.dll")]
    private static extern uint midiOutClose(IntPtr handle);

    private static void Check(uint result, string operation)
    {
        if (result != 0)
            throw new InvalidOperationException(
                operation + " returned MMRESULT " + result);
    }

    private static string Name(uint id)
    {
        Caps caps;
        Check(midiOutGetDevCapsW(new UIntPtr(id), out caps,
            (uint)Marshal.SizeOf(typeof(Caps))),
            "midiOutGetDevCapsW");
        return caps.Name;
    }

    public static void ListPorts()
    {
        for (uint id = 0, count = midiOutGetNumDevs(); id < count; ++id)
            Console.WriteLine("{0}: {1}", id, Name(id));
    }

    private static string Hex(uint message)
    {
        uint status = message & 255;
        string prefix = String.Format("{0:X2} {1:X2}",
            status, (message >> 8) & 255);
        uint type = status & 240;
        return type == 192 || type == 208
            ? prefix
            : prefix + String.Format(" {0:X2}", (message >> 16) & 255);
    }

    public static void Send(string portName)
    {
        var matching = new List<uint>();

        for (uint id = 0, count = midiOutGetNumDevs(); id < count; ++id)
            if (String.Equals(Name(id), portName, StringComparison.Ordinal))
                matching.Add(id);

        if (matching.Count != 1)
            throw new InvalidOperationException(
                "Expected one exact output name match; found " + matching.Count);

        uint selected = matching[0];
        if (!String.Equals(Name(selected), portName, StringComparison.Ordinal))
            throw new InvalidOperationException(
                "Output inventory changed; stopping.");

        IntPtr handle;
        Check(midiOutOpen(out handle, selected,
            IntPtr.Zero, IntPtr.Zero, 0), "midiOutOpen");

        try
        {
            Caps caps;
            Check(midiOutGetDevCapsW(
                new UIntPtr(unchecked((ulong)handle.ToInt64())),
                out caps, (uint)Marshal.SizeOf(typeof(Caps))),
                "midiOutGetDevCapsW(handle)");

            if (!String.Equals(caps.Name, portName, StringComparison.Ordinal))
                throw new InvalidOperationException(
                    "Opened output name mismatch; stopping.");

            Console.WriteLine("Opened test output: {0}", caps.Name);

            // WinMM packs the status in the least significant byte.
            uint[] messages = {
                0x403C80,
                0x7F3C90,
                0x003C9F,
                0x223CAF,
                0x3201B0,
                0x0000C0,
                0x007FCF,
                0x0012DF,
                0x6512EF
            };

            foreach (uint message in messages)
            {
                Check(midiOutShortMsg(handle, message),
                    "midiOutShortMsg " + Hex(message));
                Console.WriteLine("Accepted: {0}", Hex(message));
                Thread.Sleep(25);
            }

            const uint repeated = 0x403C90;
            int accepted = 0;

            var epoch = DateTime.UtcNow;
            var deadline = epoch.AddSeconds(60);

            try
            {
                while (DateTime.UtcNow < deadline)
                {
                    Check(midiOutShortMsg(handle, repeated),
                        "midiOutShortMsg burst");
                    ++accepted;
                    Thread.Sleep(200);
                }
            }
            finally
            {
                Console.WriteLine("Accepted burst: {0} x {1}",
                    accepted, Hex(repeated));
                Console.WriteLine("Timespan: {0}", DateTime.UtcNow - epoch);
            }

            Console.WriteLine("Accepted total: {0}",
                messages.Length + accepted);

            Thread.Sleep(100);
        }
        finally
        {
            Check(midiOutClose(handle), "midiOutClose");
            Console.WriteLine("Closed test output.");
        }
    }
}
'@
}

if ([string]::IsNullOrEmpty($PortName)) {
    [DqdP1Stimulus]::ListPorts()
} else {
    if ($PortName -cnotmatch '^DQD Test [A-Z]( \[[0-9]+\])?$') {
        throw 'Select only an isolated DQD Test A or DQD Test B loopMIDI port.'
    }
    [DqdP1Stimulus]::Send($PortName)
}
