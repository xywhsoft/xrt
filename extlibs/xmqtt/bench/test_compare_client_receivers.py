from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from compare_client_receivers import WARMUP, SECOND, join_receiver_trace, percentiles


class ReceiverTraceTest(unittest.TestCase):
    def test_attributes_the_same_slowest_deliveries(self):
        with TemporaryDirectory() as work:
            application = Path(work) / "application.csv"
            joined = Path(work) / "joined.csv"
            rate, start = 3000, 10_000
            due = [start + (WARMUP + index) * SECOND // rate for index in range(101)]
            delays = [10_000, 8_000, *([100] * 99)]
            offers = [1_000, 7_000, *([0] * 99)]
            application.write_text("sequence,due_ns,delivery_ns\n" + "".join(
                f"{WARMUP + i},{stamp},{stamp + delay}\n"
                for i, (stamp, delay) in enumerate(zip(due, delays, strict=True))),
                encoding="ascii")
            metrics = dict(measured=101, last_reliable_ns=due[-1] + delays[-1],
                           **percentiles(delays, "application"))
            result = join_receiver_trace(joined, application, rate, due[0], offers, metrics)
            self.assertEqual(result["tails"]["slowest_1_percent"],
                             {"deliveries": 2, "before_send_ns": 8_000, "after_send_ns": 10_000})
            self.assertEqual(result["tails"]["slowest_0_1_percent"],
                             {"deliveries": 1, "before_send_ns": 1_000, "after_send_ns": 9_000})

    def test_rejects_malformed_schedule_or_measurement(self):
        with TemporaryDirectory() as work:
            application = Path(work) / "application.csv"
            joined = Path(work) / "joined.csv"
            due = 1 + WARMUP * SECOND
            metrics = dict(measured=1, last_reliable_ns=due + 10, **percentiles([10], "application"))
            for sequence, stamp, delivery, offer in (
                (WARMUP + 1, due, due + 10, 0),
                (WARMUP, due + 1, due + 10, 0),
                (WARMUP, due, due + 10, 11),
                (WARMUP, due, due + 9, 0),
                (WARMUP, due, due + 11, 0),
            ):
                with self.subTest(sequence=sequence, stamp=stamp, delivery=delivery, offer=offer):
                    application.write_text(f"sequence,due_ns,delivery_ns\n{sequence},{stamp},{delivery}\n",
                                           encoding="ascii")
                    with self.assertRaises(RuntimeError):
                        join_receiver_trace(joined, application, 1, due, [offer], metrics)
                    self.assertFalse(joined.exists())


if __name__ == "__main__":
    unittest.main()
