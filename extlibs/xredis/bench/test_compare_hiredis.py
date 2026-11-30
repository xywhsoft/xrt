"""Regression tests for Redis comparison traces and the peer command ledger."""

from argparse import Namespace
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from compare_hiredis import analyze_trace, fixture_expected_commands


class RedisTraceTest(unittest.TestCase):
    def trace(self, rows, count, rate=100_000_000, *, burst=1):
        with TemporaryDirectory() as directory:
            trace = Path(directory) / "offers.csv"
            data = "due_ns,submitted_ns,finished_ns,outcome,status,valid\n"
            data += "".join(",".join(map(str, row)) + "\n" for row in rows)
            trace.write_text(data, encoding="ascii")
            return analyze_trace(trace, count, rate, burst=burst)

    def test_checks_shared_deadlines_and_accepts_a_short_final_burst(self):
        rows = [(due, due + 1, due + 2, 1, 0, 1) for due in (100, 100, 120, 120, 140)]
        self.assertEqual(self.trace(rows, 5, burst=2)["trace_counts"]["successful"], 5)
        for wrong_burst in (0, 1, 3, 4097):
            with self.subTest(burst=wrong_burst), self.assertRaises(ValueError):
                self.trace(rows, 5, burst=wrong_burst)

    def analyze(self, stamps, count, rate=100_000_000):
        rows = [(due, sent, sent + 100, 1, 0, 1) for due, sent in stamps]
        return self.trace(rows, count, rate)["arrival_shape"]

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

    def test_tail_uses_success_population_and_keeps_submission_with_its_reply(self):
        rows = [(100, 102, 1100, 1, 0, 1), (110, 114, 1110, 1, 0, 1)]
        rows.extend((due, due, due + 100, 1, 0, 1) for due in range(120, 1110, 10))
        rows.extend([(1110, 2110, 3110, 2, 0, 1),
                     (1120, 2120, 3120, 1, 2, 1),
                     (1130, 2130, 3130, 1, 0, 0)])
        report = self.trace(rows, len(rows))
        self.assertEqual(report["trace_counts"]["accepted"], 103)
        self.assertEqual(report["trace_counts"]["harness_capacity"], 1)
        self.assertEqual(report["trace_counts"]["corrupt"], 1)
        self.assertEqual(report["trace_counts"]["successful"], 101)
        self.assertEqual(report["successful_tails"], {
            "slowest_1_percent": {"replies": 2, "elapsed_ns": 2000, "submission_lag_ns": 6, "response_ns": 1994},
            "slowest_0_1_percent": {"replies": 1, "elapsed_ns": 1000, "submission_lag_ns": 2, "response_ns": 998},
        })

    def test_tracks_empty_success_tail(self):
        row = self.trace([(100, 101, 102, 2, 0, 1)], 1)
        for tail in row["successful_tails"].values():
            self.assertEqual(tail, {"replies": 0, "elapsed_ns": 0, "submission_lag_ns": 0, "response_ns": 0})

    def test_rejects_invalid_terminal_outcomes(self):
        for suffix in ((0, 0, 1), (7, 0, 1), (2, 1, 1), (2, 0, 0), (1, 0, 2), (1, -1, 1)):
            with self.subTest(suffix=suffix), self.assertRaises(ValueError):
                self.trace([(100, 101, 102, *suffix)], 1)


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
