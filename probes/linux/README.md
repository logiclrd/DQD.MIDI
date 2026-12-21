# P2: Linux ALSA sequencer feasibility

This is a standalone C++17 experiment, not DQD.MIDI's production backend.
The probe and fixture use independently opened nonblocking ALSA sequencer
clients in one process. All MIDI stimulus is explicitly addressed to the
fixture's ports/subscriptions; ordinary system inventory is never opened.
No hardware, desktop environment, audio service or external router is needed.

## Build and execute

On Debian/Ubuntu, install the **build-time** prerequisites if missing:

    sudo apt install g++ pkg-config libasound2-dev

From the repository root on branch `arc/midi-1-device-transport`:

    bash probes/linux/run.sh selftest
    bash probes/linux/run.sh smoke
    bash probes/linux/run.sh suite

The last command is the primary automated desktop qualification (P2-T2–T8).
The smoke test performs headless initialization, enumeration and shutdown;
the selftest only validates local message reconstruction and PC parameter
validation. The suite builds, runs local checks, initializes a real
sequencer, creates/deletes only its own virtual clients/ports, and verifies
each scripted experiment with assertions. No interactive timing is needed.
Expected runtime is seconds; 90-second timeout. Logs:
`probes/linux/artifacts/{host,selftest,smoke,suite}.log`.
Please return host.log and suite.log (and smoke.log if it differs).

- Exit 0: all asserted conditions completed. Read explicit `LIMITATION`
  and `UNEXERCISED` records: not all behavior is asserted as safe.
- Exit 77: actual native open failed; backend unavailable, not empty
  inventory or passed I/O. Check `ls -l /dev/snd/seq` and system configuration.
  Only if appropriate, a Linux administrator may enable the standard
  sequencer kernel module (e.g. `sudo modprobe snd-seq`); never change
  permissions or load kernel modules in hosted CI just to manufacture a pass.
- Exit 1: failed assertion/native call; preserve entire log, including
  `FAIL` line. Exit 124/137: timeout. Do not rerun until evidence is captured.

P2-T9 physical keyboard input is optional and **not** implemented as a probe
command: the scripted fixture must remain isolated from physical destinations.
The real desktop virtual suite is the qualification gate.

## Experiments and expected discriminating results

- T2: same-name bidirectional fixture ports, one non-MIDI port, startup
  snapshot before announcement processing with synchronous delete/recreate,
  metadata changes versus directional capability transitions; client close
  and reopen (reports exact ID reuse or not). Startup provisional tokens
  are not exposed to an application.
- T3: 44 complete structured channel messages per connection (24 varied
  messages across channel 0/15, 20 identical notes); 4 interleaved unsupported
  or malformed structured events; exact data, sequence, monotonic ns
  and independent same-endpoint receive generations asserted.
- T4: exact C0 00 and CF 7F independently decoded by fixture, no traffic
  to same-name B; invalid channel/program and input-as-output rejected.
- T5: test deliberately suspends ingress across deletion and recreation at
  explicit numeric port 20. Verify both old subscriptions absent, old
  subscriber-directed send does not reach replacement, replacement's
  send does not reach old input. A deliberately stale **new** subscription
  is separately expected to reach B; the PC is explicitly commanded to the
  private fixture, never a physical device. Trace marks the hold and
  expected limitation. Release invalidates all old generations; unaffected
  B remains active, fresh explicit selection works; post-subscribe removal
  barrier exercises local guard. T7 separately interleaves send/delete.
- T6: NO_EXPORT third-party denial vs endpoint's ability to add/remove a
  subscription when local SUBS caps permit; query + no-subscriber send
  result; local connection invalidation without endpoint retirement;
  non-exportable local ports omitting SUBS caps, exclusivity conflict,
  invalid address, missing capability, unexpected source. Mere acceptance
  never substitutes for independent peer receipt.
- T7: 100 cycles (200 opens) with explicit local port 42 reuse, data queued
  before terminal/delete/drain; independent stable input, output close,
  raw isolated local-address-reuse without draining, concurrent send versus
  deletion/recreation (no claim that syscall overlap is proven), dedicated
  worker handle with poll/pipe wake/join while idle or with data pending.
  No concurrent unsafe libasound calls on the same handle.
- T8: explicit small input pool, 4096 events sent while ingress paused;
  record sender errors and actual receive result. Actual ENOSPC or
  unavailable/non-induced result distinguished from injected loss guard;
  fail closed on shared FIFO loss, all tokens/generations invalidated.

Trace lines are newline-separated tagged key/value records. Names are logged
in hex to avoid interpreting arbitrary native name bytes as UTF-8 or using
them as identity. Fixture send/receive, source/destination, subscription
results, topology, connection generation/token/sequence and CLOCK_MONOTONIC
nanoseconds are recorded. Time is captured immediately after dequeue, before
decode/logging, not from the ALSA scheduling timestamp. The native clock
domain is **not** labelled as .NET Stopwatch ticks. The diagnostic's main
thread serializes ordinary test operations and logs directly; stress workers
do not do console I/O (except native library error reporting). This is a
bounded experiment, not a real-time production ingress architecture.

See [evidence note](../../docs/feasibility/linux.md) for evidence distinctions.
