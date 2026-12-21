# P3 — CoreMIDI native feasibility probe

This is test-only code, not a transport library or API. On a Mac with Xcode
Command Line Tools and macOS 11 or later (the experimental compile target):

```sh
git switch arc/midi-1-device-transport
git pull --ff-only
bash probes/macos/run.sh all
```

Please provide `probes/macos/bin/{host,selftest,solo,other,anchor,smoke,notify-worker,suite}.log`
(or archive that ignored directory's logs). For the run-loop follow-up on the
desktop where the initial lifecycle tests passed, use:

```sh
git pull --ff-only
bash probes/macos/run.sh suite
```

Only refreshed `host.log`, `selftest.log`, `notify-worker.log` and `suite.log`
are needed for that follow-up. The script runs separate processes with a
120-second timeout each and records actual statuses. Lifecycle/smoke do not
pump a run loop. Both notification trials first observe without pumping for
300 ms, then explicitly service the first-client thread's Core Foundation run
loop in bounded waits. The worker trial tests a first client created on a
private thread while the process main thread merely joins it; the full suite
pumps on its own main thread. No GUI event loop is used.
No physical hardware, IAC, GUI dispatcher or external software needed. Use
a normal logged-in Mac session if runner MIDI service is unavailable. Nothing
is sent to a discovered physical destination. The tests create and dispose
only their own virtual endpoints; use a quiet MIDI setup during the stale-ref
experiments, because the lookup/operation race itself is under investigation.
Do not run several suites concurrently.

- `all`: build, local parser test, isolated lifecycle modes, smoke, worker
  notification experiment, native suite.
- `build`: build and portable decoder test only.
- `smoke`, `suite`, `lifecycle`: build and selected native tests. The
  `suite` wrapper runs both `notify-worker` and `suite` independently, even
  if one fails. Inspect `NOTICE_WORKER`/`NOTICE_CONTROL` and copied `NOTICE`
  records; missing notifications remain actual failures, not inferred from
  enumeration.
- `solo`: one client and temporary port at a time, 20 repeated cycles, in a
  separate executable invocation; other system clients may still exist.
- `other`: retain another ordinary client and its port.
- `anchor`: retain a lightweight client with no ports/notification callback
  until process exit, close each temporary client/output port.
  The anchor experiment is not a production architectural decision.

`RUN mode=... status=0` and process exit 0 mean that process's asserted
conditions passed. A native initialization failure is reported as 77 (not
empty inventory and not I/O success); a later client recreation failure is 2,
assertion/cleanup failure 1, subprocess timeout 124; the wrapper exits 1
for any failure, 77 for unavailable/partial without other failure.
The workflow records unavailable as a warning with logs. Stale raw sends,
group/legacy conversion, UID assignment, offline and callback ownership
are **characterization** records even if a process succeeds. Inspect them;
a suite success alone cannot establish the arc's contract. Report any
replacement receipt on stale existing or new operations, even with native
success. Test no physical wire normalization or true driver offline/parent
loss. Notification ordinals are arrival reservation order, not native history.

CI matrix uses macOS 15 arm64 and Intel runners where available; host logs
record actual architecture/SDK/OS. Local Linux parser-only command:

```sh
c++ -std=c++17 -Wall -Wextra -Werror probes/macos/selftest.cpp -o /tmp/p3-selftest
/tmp/p3-selftest
```

See [evidence and interpretation](../../docs/feasibility/macos.md).
