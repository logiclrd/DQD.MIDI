"""Bounded non-destructive MIDIServer shutdown-race characterization.

Only this probe attempts repeated initial native creates in one process.
No production initialization or ordinary transport-test failure is retried.
Requires no hardware, but an outside live CoreMIDI client can hide the race.
"""
import argparse
import queue
import subprocess
import threading
import time
from contextlib import ExitStack

SUCCESS = ("first-success", "inline-recovered")


class Client:
    def __init__(self, binary, label, deadline):
        self.label = label
        self.deadline = deadline
        self.lines = queue.Queue()
        self.process = subprocess.Popen([binary], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, text=True)
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()

    def read(self):
        for line in self.process.stdout:
            self.lines.put(line.rstrip("\n"))
        self.lines.put(None)

    def remaining(self):
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("client-start experiment time budget exceeded")
        return min(remaining, 15)

    def line(self):
        line = self.lines.get(timeout=self.remaining())
        if line is None:
            raise RuntimeError(f"{self.label}: unexpected exit {self.process.poll()}")
        print(f"{self.label}: {line}", flush=True)
        return line

    def send(self, command):
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()

    def arm(self):
        if not self.line().startswith("ARMED pid="):
            raise RuntimeError(f"{self.label}: failed to arm")

    def result(self):
        while True:
            line = self.line()
            if line.startswith("RESULT "):
                outcome = line.split()[1]
                if outcome == "exhausted":
                    self.wait(78)
                elif outcome not in SUCCESS:
                    raise RuntimeError(f"{self.label}: unexpected native result {outcome}")
                return outcome
            if not line.startswith("ATTEMPT "):
                raise RuntimeError(f"{self.label}: unexpected probe line")

    def wait(self, expected):
        rc = self.process.wait(timeout=self.remaining())
        if rc != expected:
            raise RuntimeError(f"{self.label}: process returned {rc}, expected {expected}")

    def quit(self):
        self.send("quit")
        self.wait(0)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait(timeout=5)
        self.reader.join(timeout=5)
        self.process.stdin.close()
        self.process.stdout.close()


def fresh_control(binary, deadline):
    # At this point both prior processes have exited. Allow the last-client
    # transition to settle; the control must succeed on its first create.
    time.sleep(0.8)
    with Client(binary, "fresh-control", deadline) as control:
        control.arm()
        control.send("go")
        outcome = control.result()
        if outcome in SUCCESS:
            control.quit()
        if outcome != "first-success":
            raise RuntimeError(f"fresh-process control did not recover: {outcome}")


def experiment(binary, cycles, seconds):
    deadline = time.monotonic() + seconds
    # Contender pre-armed before dropping the holder. Vary across overlap
    # and after confirmed process exit, not just slow Python launch timing.
    schedules = ("overlap", "overlap", 0, 0.001, 0.005, 0.025, 0.1)
    for cycle in range(cycles):
        if deadline - time.monotonic() < 5:
            print(f"NO_REPRODUCTION completed_cycles={cycle} (time budget)", flush=True)
            return
        with ExitStack() as stack:
            holder = stack.enter_context(Client(binary, f"{cycle}/holder", deadline))
            holder.arm()
            holder.send("go")
            outcome = holder.result()
            if outcome in SUCCESS and outcome != "first-success":
                holder.quit()
            if outcome == "first-success":
                contender = stack.enter_context(Client(binary, f"{cycle}/contender", deadline))
                contender.arm()
                delay = schedules[cycle % len(schedules)]
                holder.send("quit")
                if delay != "overlap":
                    holder.wait(0)
                    time.sleep(delay)
                contender.send("go")
                holder.wait(0)
                outcome = contender.result()
                if outcome in SUCCESS:
                    contender.quit()
        if outcome == "inline-recovered":
            print(f"OBSERVED_INLINE_RECOVERY cycle={cycle}", flush=True)
            return
        if outcome == "exhausted":
            fresh_control(binary, deadline)
            print(f"OBSERVED_INLINE_EXHAUSTION_FRESH_PROCESS_SUCCESS cycle={cycle}", flush=True)
            return
    print(f"NO_REPRODUCTION completed_cycles={cycles} (not a recovery qualification)", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary")
    parser.add_argument("--cycles", type=int, default=80)
    parser.add_argument("--seconds", type=float, default=90)
    args = parser.parse_args()
    if args.cycles <= 0 or args.seconds < 10:
        parser.error("use positive cycles and at least 10 seconds")
    experiment(args.binary, args.cycles, args.seconds)
