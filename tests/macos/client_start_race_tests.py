"""Harness control-flow tests using disposable synthetic subprocesses, not CoreMIDI."""
import contextlib
import io
import pathlib
import tempfile
import unittest
from client_start_race import experiment

FIXTURE = """
import pathlib, sys
count = pathlib.Path(__file__).with_suffix(".count")
index = int(count.read_text()) if count.exists() else 0
count.write_text(str(index + 1))
outcome, exit_after_success = SCENARIOS[index]
print("ARMED pid=fixture", flush=True)
assert input() == "go"
print("ATTEMPT synthetic", flush=True)
print("RESULT " + outcome, flush=True)
if outcome in ("first-success", "inline-recovered"):
    assert input() == "quit"
    sys.exit(exit_after_success)
sys.exit(78 if outcome == "exhausted" else 1)
"""


class HarnessTests(unittest.TestCase):
    def run_case(self, scenarios, message=None, error=None):
        with tempfile.TemporaryDirectory() as directory:
            binary = pathlib.Path(directory) / "fixture"
            binary.write_text("#!/usr/bin/env python3\nSCENARIOS = " + repr(scenarios) + "\n" + FIXTURE)
            binary.chmod(0o755)
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                if error:
                    with self.assertRaisesRegex(RuntimeError, error):
                        experiment(str(binary), 1, 15)
                else:
                    experiment(str(binary), 1, 15)
            self.assertEqual(int(binary.with_suffix(".count").read_text()), len(scenarios))
            if message:
                self.assertIn(message, output.getvalue())

    def test_no_reproduction_is_not_recovery(self):
        self.run_case([("first-success", 0)] * 2, "NO_REPRODUCTION")

    def test_inline_recovery(self):
        self.run_case([("first-success", 0), ("inline-recovered", 0)], "OBSERVED_INLINE_RECOVERY")

    def test_inline_exhaustion_fresh_success(self):
        self.run_case([("first-success", 0), ("exhausted", 0), ("first-success", 0)],
                      "OBSERVED_INLINE_EXHAUSTION_FRESH_PROCESS_SUCCESS")

    def test_fresh_control_failure(self):
        self.run_case([("first-success", 0), ("exhausted", 0), ("exhausted", 0)],
                      error="fresh-process control did not recover")

    def test_unrelated_error(self):
        self.run_case([("first-success", 0), ("unrelated-error", 0)], error="unexpected native result")

    def test_post_success_failure(self):
        self.run_case([("first-success", 0), ("first-success", 7)], error="process returned 7")

    def test_holder_failure(self):
        self.run_case([("exhausted", 0), ("first-success", 0)],
                      "OBSERVED_INLINE_EXHAUSTION_FRESH_PROCESS_SUCCESS")


if __name__ == "__main__":
    unittest.main()
