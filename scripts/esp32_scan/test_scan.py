# SPDX-License-Identifier: AGPL-3.0-or-later
"""Offline tests of the host scanner, including its command-line output."""
from contextlib import redirect_stdout, redirect_stderr, nullcontext
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch, Mock

import numpy as np

if __package__:
    from . import scan, nr, test_detect, test_nr
else:
    import scan
    import nr
    import test_detect
    import test_nr


class ScanTests(unittest.TestCase):
    def test_invalid_args_do_not_open_port(self):
        for args in (["--rate", "80000000"], ["--mhz", "900"], ["--bursts", "0"],
                     ["--verify", "--rate", "40000000"], ["--scs", "30"],
                     ["--verify", "--bursts", "1"], ["--verify", "--verify-bursts", "1"]):
            with self.subTest(args=args), patch.object(scan, "connect") as connect, \
                    redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as exc:
                scan.main(["--port", "mock", "--mhz", "2140"] + args)
            self.assertEqual(exc.exception.code, 2)
            connect.assert_not_called()

    def test_sweep_coverage(self):
        for band, (lo, hi) in scan.BANDS.items():
            for points in (None, nr.band_points(band)):
                plan = scan.plan(band, None, 0, nr_points=points)
                hz = [center * 1_000_000 + offset for center, offsets in plan for offset in offsets]
                expected = points or range(lo * 1_000_000, hi * 1_000_000, 100_000)
                self.assertEqual(hz, list(expected))

    def test_replay(self):
        x = test_detect.burst(358, 0, 2192, 15000)
        data = np.clip(np.round(3 * x.view(float)), -128, 127).astype(np.int8).tobytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test.iq8"
            path.write_bytes(data + bytes(len(data)) + data)
            output = io.StringIO()
            with redirect_stdout(output):
                scan.main(["--input", str(path), "--mhz", "1931.7", "--json"])
            report = json.loads(output.getvalue())
            self.assertEqual((report["mode"], report["bursts"]), ("replay", 3))
            cell, = report["cells"]
            self.assertEqual((cell["mhz"], cell["pci"], cell["hits"]), (1931.7, 358, 2))
            self.assertTrue(cell["repeated"])
        with self.assertRaises(ValueError):
            list(scan.recording(io.BytesIO(data + b"x"), scan.RATE))

    def test_replay_does_not_join_check_bursts(self):
        frame = b"\x01\x02" * scan.SAMPLES
        stream = io.BytesIO(frame + b"\xff\xfe" * scan.SAMPLES)
        a, b = scan.recording(stream, scan.CHECK_RATE)
        self.assertTrue(np.all(a == 1 + 2j))
        self.assertTrue(np.all(b == -1 - 2j))

    def test_fractional_ssb(self):
        # The receiver tunes whole MHz, the NR SSB usually lies between them.
        rx = Mock(retries=0)
        rx.capture.side_effect = [test_nr.burst(377, 15, 162000),
                                  np.zeros(scan.SAMPLES, dtype=np.complex64)]
        output = io.StringIO()
        with patch.object(scan, "connect", return_value=nullcontext(rx)), \
                redirect_stdout(output), redirect_stderr(io.StringIO()):
            scan.main(["--port", "mock", "--mhz", "2112.15", "--nr", "--bursts", "2", "--json"])
        rx.tune.assert_called_once_with(2112)
        self.assertEqual(rx.capture.call_count, 2)
        report = json.loads(output.getvalue())
        cell, = report["cells"]
        self.assertEqual((cell["mhz"], cell["pci"], cell["hits"]), (2112.15, 377, 1))
        self.assertFalse(cell["repeated"])

    def test_change_sample_rate_and_recenter(self):
        x = test_detect.burst(358, 0, 2192, -2_287_000)
        y = test_detect.burst(1, 5, 2192, -2_285_000)
        rx = Mock(retries=0)
        rx.capture.side_effect = [x, x, y]
        stats = scan.measure(rx, 1934, [-2_300_000], scan.RATE, 3, scan.detect)
        x40 = test_detect.burst(358, 0, 2192, -287_000, rate=scan.CHECK_RATE)
        rx.capture.side_effect = [x40, x40]
        scan.recheck(rx, stats, scan.detect, 2)
        rx.tune.assert_called_with(1932)
        rx.capture.assert_called_with(scan.CHECK_RATE)
        self.assertEqual([(c["pci"], c["hits"], c.get("check_hits")) for c in stats["cells"]],
                         [(1, 1, None), (358, 2, 2)])

    def test_verify_requires_two_matching_bursts_at_each_rate(self):
        x = test_nr.burst(377, 15, 162000)
        y = test_nr.burst(377, 15, 162000, rate=scan.CHECK_RATE)
        # A reversed spectrum with the same PCI is a different observation.
        for last, hits, verified in ((y, 2, 1), (y.conj(), 1, 0)):
            with self.subTest(hits=hits):
                rx = Mock(retries=0)
                rx.capture.side_effect = [x, x, y, last]
                output = io.StringIO()
                with patch.object(scan, "connect", return_value=nullcontext(rx)), \
                        redirect_stdout(output), redirect_stderr(io.StringIO()):
                    scan.main(["--port", "mock", "--mhz", "2112.15", "--nr", "--bursts", "2",
                               "--verify", "--verify-bursts", "2"])
                report = output.getvalue()
                self.assertIn(f"{hits}/2 hits at 40 MS/s", report)
                self.assertIn(f"{verified} repeated at both 16 and 40 MS/s", report)
                self.assertEqual("inconclusive" in report, not verified)


if __name__ == "__main__":
    unittest.main()
