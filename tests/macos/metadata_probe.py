"""Characterize the raw Apple manager, without loading DQD.MIDI."""
import select
import subprocess
import sys

def reply(process):
    ready, _, _ = select.select([process.stdout], [], [], 15)
    if not ready:
        raise TimeoutError("Raw cache fixture reply")
    return process.stdout.readline().strip()

def stop(process, command=None):
    if process.poll() is None:
        if command:
            process.stdin.write(command + "\n")
            process.stdin.flush()
        elif process.stdin and not process.stdin.closed:
            process.stdin.close()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

def observer():
    return subprocess.Popen([sys.argv[2]], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, text=True, bufsize=1)

def observe(process, refs, label):
    process.stdin.write(" ".join(refs) + "\n")
    process.stdin.flush()
    output, _ = process.communicate(timeout=15)
    print(label, output, f"exit={process.returncode}", flush=True)
    if process.returncode not in (0, 77):
        raise RuntimeError("Raw observer failed")

for mode in ("metadata", "metadata-static"):
    peer = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, text=True, bufsize=1)
    warm = observer()
    try:
        assert reply(peer) == "READY"
        ready = reply(warm)
        if not ready.startswith("READY "):
            print(mode, "raw observer unavailable:", ready, flush=True)
            assert warm.wait(timeout=10) == 77
            continue
        print(mode, "preexisting manager:", ready, flush=True)
        peer.stdin.write(mode + "\n")
        peer.stdin.flush()
        fields = reply(peer).split()
        if fields[0] == "UNAVAILABLE":
            print(mode, "peer unavailable:", fields, flush=True)
            continue
        assert len(fields) == 3 and fields[0] == "OK", fields
        observe(warm, fields[1:], mode + " preexisting cache")
        cold = observer()
        try:
            ready = reply(cold)
            assert ready.startswith("READY "), ready
            print(mode, "fresh manager:", ready, flush=True)
            observe(cold, fields[1:], mode + " fresh cache")
        finally:
            stop(cold)
    finally:
        stop(warm)
        stop(peer, "quit")
        assert peer.returncode == 0
