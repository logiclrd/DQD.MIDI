"""Exercise real candidate CLI with the existing independent CoreMIDI peer."""
from pathlib import Path
import queue
import re
import signal
import subprocess
import threading
import time
from package import require


class Process:
    def __init__(self, argv, cwd, env):
        self.process = subprocess.Popen([str(a) for a in argv], cwd=cwd, env=env,
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, bufsize=1)
        self.lines = queue.Queue()
        def reader():
            for line in self.process.stdout:
                print(f"  {Path(argv[0]).name}: {line.rstrip()}", flush=True)
                self.lines.put(line.rstrip("\n"))
            self.lines.put(None)
        self.thread = threading.Thread(target=reader, daemon=True)
        self.thread.start()

    def until(self, predicate, seconds=15):
        deadline = time.monotonic() + seconds
        while True:
            line = self.lines.get(timeout=max(0.01, deadline-time.monotonic()))
            require(line is not None, "process ended before expected response")
            if predicate(line):
                return line
            require(time.monotonic() < deadline, "response timeout")

    def send(self, line):
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def wait(self, expected):
        actual = self.process.wait(timeout=20)
        self.thread.join(timeout=5)
        require(actual == expected, f"exit {actual}, expected {expected}")

    def __enter__(self):
        return self

    def __exit__(self, *args):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=5)
        self.thread.join(timeout=5)
        self.process.stdin.close()
        self.process.stdout.close()


def mac_cli(exe, peer, cwd, env):
    with Process([peer], cwd, env) as fixture:
        fixture.until(lambda s: s == "READY")
        def command(cmd):
            fixture.send(cmd)
            return fixture.until(lambda s: s.startswith(("OK", "ERR", "UNAVAILABLE"))).split()
        def add(slot):
            result = command(f"add {slot}")
            require(result[0] == "OK" and len(result) == 5, "actual peer creation")
            return result[1], result[2]
        source, dest = add(0)
        add(1) # deliberately unrelated output/input
        def select(cli, direction, ref):
            pattern = re.compile(rf"^\[(\d+)\] {direction}: .*\[CoreMIDI (?:source|destination) ref={ref} ")
            selected = None
            while True:
                line = cli.until(lambda l: bool(pattern.match(l)) or l.startswith("Select "))
                if line.startswith("Select "):
                    break
                selected = pattern.match(line)[1]
            require(selected is not None, "exact fixture absent in current CLI snapshot")
            cli.send(selected)
            cli.until(lambda l: l.startswith("Opened "))
        with Process([exe, "send", "2", "42", "3"], cwd, env) as cli:
            select(cli, "Output", dest)
            cli.until(lambda l: "Native acceptance (not delivery): C2 2A" in l)
            cli.until(lambda l: "Terminal " in l and "reason=Closed" in l)
            cli.wait(0)
        deadline = time.monotonic()+10
        while True:
            response = command("recv")
            require(response[0] == "OK", "peer output trace")
            if response[1] != "0":
                require(len(response)==4 and response[1:3]==["1","0"] and int(response[3],16)==0x23c22a00,
                        f"exact two-byte group/channel/program, one selected sink only: {response}")
                break
            require(time.monotonic()<deadline, "no actual peer send")
            time.sleep(0.05)
        require(command("recv")==["OK","0"], "no unsolicited sends")
        with Process([exe, "listen", "3", "20"], cwd, env) as cli:
            select(cli, "Input", source)
            require(command("emit 0 23903C00")==["OK"], "actual input stimulus")
            cli.until(lambda l: l.startswith("RX 90 3C 00 group=3") and "sequence=1" in l and "frequency=" in l)
            require(command("drop 0")==["OK"], "actual route removal")
            cli.until(lambda l: "Terminal " in l and "reason=EndpointLost" in l)
            cli.wait(3)
        with Process([exe, "watch", "30"], cwd, env) as cli:
            cli.until(lambda l: "Explicit refresh." in l)
            # Ensure explicit refresh/snapshot has finished before topology changes.
            cli.until(lambda l: l.startswith("Inventory revision="))
            add(0)
            cli.until(lambda l: l.startswith("Change revision=") and "Upsert" in l)
            require(command("drop 0")==["OK"], "watch removal")
            cli.until(lambda l: l.startswith("Change revision=") and "Removed" in l)
            cli.process.send_signal(signal.SIGINT)
            cli.until(lambda l: "Watch stopped" in l)
            cli.wait(0)
        require(command("drop 1")==["OK"], "unrelated fixture teardown")
        fixture.send("quit")
        fixture.wait(0)
    print("CLI actual peer: exact program, input, loss terminal, topology, refresh, Ctrl+C PASS")
