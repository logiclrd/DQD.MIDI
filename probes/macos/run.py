"""Run isolated processes; preserve actual exit codes and all trace logs."""
import pathlib
import subprocess
import sys

modes = {
    "all": ["solo", "other", "anchor", "smoke", "notify-worker", "suite"],
    "lifecycle": ["solo", "other", "anchor"],
    "smoke": ["smoke"],
    "suite": ["notify-worker", "suite"],
}
if len(sys.argv) != 2 or sys.argv[1] not in modes:
    sys.exit("expected all, lifecycle, smoke, or suite")
results = {}
for mode in modes[sys.argv[1]]:
    path = pathlib.Path("bin") / (mode + ".log")
    with path.open("wb") as output:
        try:
            rc = subprocess.run(["bin/probe", mode], stdout=output,
                                stderr=subprocess.STDOUT, timeout=120).returncode
        except subprocess.TimeoutExpired:
            rc = 124
    print(path.read_text(encoding="utf-8", errors="replace"), end="", flush=True)
    print(f"PROCESS mode={mode} exit={rc} log={path}", flush=True)
    results[mode] = rc
print("SUMMARY", results, flush=True)
# Keep unavailable distinct from any assertion/restart failure.
if any(rc not in (0, 77) for rc in results.values()):
    sys.exit(1)
sys.exit(77 if any(rc == 77 for rc in results.values()) else 0)
