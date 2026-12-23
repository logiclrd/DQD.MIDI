using System.Diagnostics;
using DQD.MIDI;

// Retry only fresh initial observations, before a selection or route exists.
// Never invoke this around process preparation, a selected route, or traffic.
internal static class StartupRetry
{
    internal static T Run<T>(Func<T> establish, Action<MidiTransportException> reportRetry,
        CancellationToken stop, TimeSpan budget, TimeSpan delay)
    {
        var elapsed = Stopwatch.StartNew();
        while (true)
        {
            stop.ThrowIfCancellationRequested();
            try { return establish(); }
            catch (MidiTransportException error) when (error.Failure == MidiFailure.HistoryLost)
            {
                if (elapsed.Elapsed >= budget) throw;
                reportRetry(error);
                var remaining = budget - elapsed.Elapsed;
                if (remaining <= TimeSpan.Zero) throw;
                if (stop.WaitHandle.WaitOne(remaining < delay ? remaining : delay))
                    stop.ThrowIfCancellationRequested();
                if (elapsed.Elapsed >= budget) throw;
            }
        }
    }
}
