"""Characterize the raw Apple manager, without loading DQD.MIDI.

A successful execution is a raw observation, not group qualification.
"""
import select
import subprocess
import sys

def reply(process):
    ready, _, _ = select.select([process.stdout], [], [], 15)
    if not ready:
        raise TimeoutError("Raw cache fixture reply")
    value = process.stdout.readline().strip()
    if not value:
        raise RuntimeError(f"Raw cache fixture exited: {process.poll()}")
    return value

def send(process, command):
    process.stdin.write(command + "\n")
    process.stdin.flush()

def stop(process):
    if process.poll() is None:
        try:
            send(process, "quit")
        except BrokenPipeError:
            pass
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

def observer():
    return subprocess.Popen([sys.argv[2]], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, text=True, bufsize=1)

def observe(process, refs, label):
    send(process, " ".join(refs))
    print(label + ": " + reply(process), flush=True)

def fresh(refs, label):
    process = observer()
    try:
        ready = reply(process)
        assert ready.startswith("READY "), ready
        print(label, "fresh manager:", ready, flush=True)
        observe(process, refs, label + " fresh cache")
    finally:
        stop(process)
        assert process.returncode == 0

def command(peer, op):
    send(peer, op)
    result = reply(peer).split()
    print("peer", op, " ".join(result), flush=True)
    return result

for mode in ("metadata", "metadata-static"):
    peer = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, text=True, bufsize=1)
    warm = observer()
    cold = None
    try:
        assert reply(peer) == "READY"
        ready = reply(warm)
        if not ready.startswith("READY "):
            print(mode, "raw observer unavailable:", ready, flush=True)
            assert warm.wait(timeout=10) == 77
            continue
        print(mode, "preexisting manager:", ready, flush=True)
        fields = command(peer, mode)
        if fields[0] == "UNAVAILABLE":
            continue
        assert len(fields) == 3 and fields[0] == "OK", fields
        refs = fields[1:]
        observe(warm, refs, mode + " initial preexisting cache")
        cold = observer()
        ready = reply(cold)
        assert ready.startswith("READY "), ready
        print(mode, "fresh manager after registration:", ready, flush=True)
        observe(cold, refs, mode + " initial fresh cache")
        # In both already-live caches inspect actual values and aggregate
        # delivery counts after each genuine provider mutation. Fresh cache
        # after disable distinguishes an update confined to local client
        # properties from a cache that changed but delivered no notification.
        actions = ("configure-meta-away", "configure-meta", "disable-meta", "enable-meta") if mode == "metadata" else ("drop-meta", "restore-meta-endpoint")
        for op in actions:
            result = command(peer, op)
            if result[0] != "OK":
                print(mode, "provider mutation unavailable", op, flush=True)
                break
            if op == "restore-meta-endpoint":
                assert len(result) == 3, result
                refs = result[1:]
            observe(warm, refs, mode + " " + op + " preexisting cache")
            observe(cold, refs, mode + " " + op + " second live cache")
            if op in ("disable-meta", "enable-meta", "drop-meta", "restore-meta-endpoint"):
                fresh(refs, mode + " " + op)
    finally:
        if cold:
            stop(cold)
        stop(warm)
        stop(peer)
        assert peer.returncode == 0
print("RAW_CACHE_OBSERVATION_COMPLETE (not a directional qualification)", flush=True)
