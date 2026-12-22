"""Real resource-count executable with independent exact-ref virtual peer."""
import select
import subprocess
import sys

peer = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                        text=True, bufsize=1)
def reply(process):
    ready, _, _ = select.select([process.stdout], [], [], 10)
    if not ready:
        raise TimeoutError("Native peer reply")
    return process.stdout.readline()

consumer = subprocess.Popen([sys.argv[2]], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            text=True, bufsize=1)
try:
    assert reply(peer).strip() == "READY"
    assert reply(consumer).strip() == "READY"
    peer.stdin.write("add 0\n")
    peer.stdin.flush()
    fields = reply(peer).split()
    assert len(fields) == 5 and fields[0] == "OK", fields
    output, _ = consumer.communicate(" ".join(fields[1:3])+"\n", timeout=90)
    print(output, end="", flush=True)
    assert consumer.returncode == 0, consumer.returncode
finally:
    if consumer.poll() is None:
        consumer.kill()
        consumer.wait()
    if peer.poll() is None:
        peer.stdin.write("quit\n")
        peer.stdin.flush()
        try:
            peer.wait(timeout=10)
        except subprocess.TimeoutExpired:
            peer.kill()
            peer.wait()
assert peer.returncode == 0
