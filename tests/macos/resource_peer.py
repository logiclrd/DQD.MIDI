"""Real resource-count executable with independent exact-ref virtual peer."""
import select
import subprocess
import sys

peer = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                        text=True, bufsize=1)
def reply():
    ready, _, _ = select.select([peer.stdout], [], [], 10)
    if not ready:
        raise TimeoutError("Native peer reply")
    return peer.stdout.readline()

try:
    assert reply().strip() == "READY"
    peer.stdin.write("add 0\n")
    peer.stdin.flush()
    fields = reply().split()
    assert len(fields) == 5 and fields[0] == "OK", fields
    subprocess.run([sys.argv[2], fields[1], fields[2]], check=True, timeout=90)
finally:
    if peer.poll() is None:
        peer.stdin.write("quit\n")
        peer.stdin.flush()
        try:
            peer.wait(timeout=10)
        except subprocess.TimeoutExpired:
            peer.kill()
            peer.wait()
assert peer.returncode == 0
