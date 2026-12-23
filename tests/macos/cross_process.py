"""Controlled native history characterization, separate product/peer processes."""
import subprocess
import sys

def line(process):
    value = process.stdout.readline().strip()
    if not value:
        raise RuntimeError("fixture exited prematurely")
    print(value, flush=True)
    return value

def send(process, command):
    process.stdin.write(command + "\n")
    process.stdin.flush()

def result(observer):
    while True:
        value = line(observer)
        if value.startswith("RESULT "):
            return tuple(int(x) for x in value.split()[1:])

with subprocess.Popen(sys.argv[1:3], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as observer:
    if line(observer) != "READY":
        raise RuntimeError("observer unavailable")
    with subprocess.Popen([sys.argv[3]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as peer:
        if line(peer) != "READY":
            raise RuntimeError("peer unavailable")
        send(peer, "add 0")
        add = line(peer).split()
        if len(add) != 5 or add[0] != "OK":
            raise RuntimeError("fixture add failed")
        source, dest = add[1:3]
        send(observer, f"2 {source} {dest}")  # kMIDIMsgObjectAdded
        a = result(observer)
        send(peer, "drop 0")
        if line(peer) != "OK":
            raise RuntimeError("fixture drop failed")
        send(observer, f"3 {source} {dest}")  # kMIDIMsgObjectRemoved
        r = result(observer)
        send(peer, "quit")
        if peer.wait(timeout=10) != 0:
            raise RuntimeError("peer cleanup failed")
    send(observer, "0")
    if observer.wait(timeout=10) != 0:
        raise RuntimeError("observer cleanup failed")
    print("Cross-process native history", a, r, flush=True)
    if a != (1, 1, 1, 1) or r != (1, 1, 0, 0):
        raise RuntimeError("Supported library-first cross-process native history failed")
