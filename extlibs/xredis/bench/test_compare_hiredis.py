"""Regression tests for Redis comparison traces and the peer command ledger."""

from argparse import Namespace
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from compare_hiredis import arrival_shape, fixture_expected_commands


class RedisArrivalShapeTest(unittest.TestCase):
    def analyze(self, stamps, count, rate=100_000_000):
        with TemporaryDirectory() as directory:
            trace = Path(directory) / "offers.csv"
            data = "due_ns,submitted_ns,finished_ns,outcome,status,valid\n"
            data += "".join(f"{due},{sent},{sent + 100},1,0,1\n" for due, sent in stamps)
            trace.write_text(data, encoding="ascii")
            return arrival_shape(trace, count, rate)

    def test_keeps_late_offers_and_short_gaps_visible(self):
        report = self.analyze([(100, 120), (110, 121), (120, 122), (130, 130)], 4)
        self.assertEqual(report, {"offers_late_one_period": 2, "gaps_under_half_period": 2,
                                  "submission_bursts": 2, "burst_records_p95": 3, "burst_records_max": 3})

    def test_half_period_boundary_is_exclusive(self):
        report = self.analyze([(100, 103), (102, 104), (104, 105)], 3, rate=500_000_000)
        self.assertEqual(report["offers_late_one_period"], 2)
        self.assertEqual(report["gaps_under_half_period"], 0)
        self.assertEqual(report["burst_records_p95"], 1)

    def test_rejects_invalid_offer_ledgers(self):
        for times, count in (
            ([(100, 100)], 2),
            ([(100, 100), (110, 110)], 1),
            ([(100, 103), (111, 115)], 2),
            ([(100, 99)], 1),
            ([(100, 125), (110, 120)], 2),
        ):
            with self.subTest(times=times, count=count), self.assertRaises(ValueError):
                self.analyze(times, count)


class RedisFixtureLedgerTest(unittest.TestCase):
    def test_mixed_counts_follow_admission_after_capacity_rejections(self):
        args = Namespace(connections=4, mixed=True)
        runs = [
            {"verified": True, "accounted": True,
             "metrics": {"accepted": 16, "successful": 16, "corrupt": 0,
                         "accepted_get": 12, "accepted_set": 4}},
            {"verified": False, "accounted": True,
             "metrics": {"accepted": 11, "successful": 11, "corrupt": 0,
                         "accepted_get": 8, "accepted_set": 3, "harness_capacity": 5}},
        ]
        self.assertEqual(fixture_expected_commands(args, runs), {"hello": 8, "ping": 8, "get": 20, "set": 9})

    def test_echo_counts_follow_admission(self):
        args = Namespace(connections=2, mixed=False)
        run = {"verified": False, "accounted": True,
               "metrics": {"accepted": 3, "successful": 3, "corrupt": 0, "harness_capacity": 1}}
        self.assertEqual(fixture_expected_commands(args, [run]), {"hello": 2, "ping": 2, "echo": 3})

    def test_unknown_wire_outcomes_leave_exact_counts_unverified(self):
        args = Namespace(connections=1, mixed=False)
        cases = ({"verified": False},
                 {"accounted": True, "metrics": {"accepted": 4, "successful": 3, "corrupt": 0}},
                 {"accounted": True, "metrics": {"accepted": 3, "successful": 3, "corrupt": 1}})
        for run in cases:
            with self.subTest(run=run):
                self.assertIsNone(fixture_expected_commands(args, [run]))


if __name__ == "__main__":
    unittest.main()
