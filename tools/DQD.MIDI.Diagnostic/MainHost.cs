using System.Collections.Concurrent;
using System.Runtime.InteropServices;

// Host-owned OS main thread service, independent of DQD.MIDI. No CoreMIDI
// calls here. Synchronous Main remains on the actual main thread.
internal sealed class MainHost
{
    private readonly ConcurrentQueue<Action> queue = new();
    private readonly bool mac = OperatingSystem.IsMacOS();
    [DllImport("/usr/lib/libSystem.B.dylib")]
    private static extern int pthread_main_np();
    [DllImport("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")]
    private static extern int CFRunLoopRunInMode(nint mode, double seconds, byte returnAfterSourceHandled);

    public void Post(Action action) => queue.Enqueue(action);

    public void OnMain(Action action)
    {
        if (!mac) { action(); return; }
        var done = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        Post(() =>
        {
            try { action(); done.SetResult(); }
            catch (Exception error) { done.SetException(error); }
        });
        done.Task.GetAwaiter().GetResult();
    }

    public int Run(Func<int> work)
    {
        if (!mac) return work();
        if (pthread_main_np() == 0) throw new InvalidOperationException("Not on the actual OS main thread.");
        var cf = NativeLibrary.Load("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation");
        try
        {
            nint mode = Marshal.ReadIntPtr(NativeLibrary.GetExport(cf, "kCFRunLoopDefaultMode"));
            var task = Task.Run(work);
            while (!task.IsCompleted)
            {
                while (queue.TryDequeue(out var action)) action();
                _ = CFRunLoopRunInMode(mode, 0.025, 0);
                // CF may return immediately when no sources are installed.
                Thread.Sleep(5);
            }
            return task.GetAwaiter().GetResult();
        }
        finally { NativeLibrary.Free(cf); }
    }
}
