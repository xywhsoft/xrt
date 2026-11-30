import contextlib
from io import StringIO
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from extlibs.xcron.bench import run_scheduler_cohorts as runner


def observed(program, cpu, waves, active, dormant, drive, *, require_wait_phases):
    return {"verified_callbacks": active * waves, "samples_ns": [(1, 2, 1)] * waves}


class SchedulerCohortTest(unittest.TestCase):
    def run_cohorts(self, observe, *options):
        with tempfile.TemporaryDirectory() as temporary:
            program = Path(temporary) / "benchmark"
            program.write_bytes(b"test image")
            report = Path(temporary) / "cohorts.jsonl"
            argv = ["run_scheduler_cohorts.py", str(program), "--cpu", "0",
                    "--report", str(report), "--waves", "1", "--repeats", "2",
                    "--active-tasks", "64", "--include-poll", *options]
            with patch.object(sys, "argv", argv), patch.object(runner, "observe", observe):
                with contextlib.redirect_stderr(StringIO()):
                    status = runner.main()
            events = [json.loads(line) for line in report.read_text(encoding="utf-8").splitlines()]
        return status, events

    def test_failure_is_local_to_its_scheduled_arm(self):
        outcomes = iter((None, ValueError("late wake at measured wave 1"), None, None,
                         subprocess.TimeoutExpired(cmd="benchmark", timeout=31), None))

        def observe(program, cpu, waves, active, dormant, drive, *, require_wait_phases):
            failure = next(outcomes)
            if failure is not None:
                raise failure
            return observed(program, cpu, waves, active, dormant, drive,
                            require_wait_phases=require_wait_phases)

        status, events = self.run_cohorts(observe, "--continue-on-failure")
        self.assertEqual(status, 1)
        self.assertTrue(events[0]["continue_on_failure"])
        slots = [event for event in events if event["event"] in ("run", "failed_trial")]
        self.assertEqual([(entry["drive"], entry["repeat"]) for entry in slots],
                         [("wait", 1), ("waiter-precise", 1), ("poll", 1),
                          ("waiter-precise", 2), ("poll", 2), ("wait", 2)])
        failed = [entry for entry in slots if entry["event"] == "failed_trial"]
        self.assertEqual([(entry["active"], entry["dormant"]) for entry in failed], [(64, 960)] * 2)
        self.assertEqual([(entry["drive"], entry["repeat"]) for entry in failed],
                         [("waiter-precise", 1), ("poll", 2)])
        self.assertIn("late wake", failed[0]["error"])
        self.assertIn("timed out", failed[1]["error"])
        self.assertEqual([entry["drive"] for entry in events if entry["event"] == "series"],
                         ["wait"])
        self.assertEqual(events[-1]["event"], "failed")
        self.assertEqual(events[-1]["failed_trials"], 2)
        self.assertEqual(events[-1]["verified_callbacks"], 256)

    def test_default_stops_at_the_first_trial_failure(self):
        def observe(*args, **kwargs):
            raise ValueError("invalid samples")

        status, events = self.run_cohorts(observe)
        self.assertEqual(status, 1)
        self.assertEqual([entry["event"] for entry in events], ["start", "failed"])
        self.assertEqual(events[-1]["error"], "invalid samples")

    def test_launch_errors_and_interruptions_end_the_campaign(self):
        for exception, status, last in ((FileNotFoundError("missing program"), 1, "failed"),
                                        (KeyboardInterrupt(), 130, "cancelled")):
            with self.subTest(last=last):
                def observe(*args, **kwargs):
                    raise exception
                actual, events = self.run_cohorts(observe, "--continue-on-failure")
                self.assertEqual(actual, status)
                self.assertEqual([entry["event"] for entry in events], ["start", last])

    def test_complete_campaign_verifies_every_arm(self):
        status, events = self.run_cohorts(observed, "--continue-on-failure")
        self.assertEqual(status, 0)
        self.assertEqual(sum(entry["event"] == "run" for entry in events), 6)
        self.assertEqual(sum(entry["event"] == "series" for entry in events), 3)
        self.assertEqual(events[-1], {"event": "complete", "verified_callbacks": 384})


if __name__ == "__main__":
    unittest.main()

