# SPDX-License-Identifier: AGPL-3.0-or-later
"""Hardware-free, including test-cell samples from native/test.sh."""
from contextlib import redirect_stdout, redirect_stderr
from io import BytesIO, StringIO
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import numpy as np

if __package__:
    from . import broadcast, scan
else:
    import broadcast
    import scan


FIXTURE = broadcast.HELPER.with_name('fixture')


class BroadcastTests(unittest.TestCase):
    def test_requirements_before_port_open(self):
        for extra in (['--nr'], ['--rate', '40000000'], ['--continuous']):
            with self.subTest(extra=extra), patch.object(scan, 'connect') as connect, \
                    redirect_stderr(StringIO()), self.assertRaises(SystemExit):
                scan.main(['--port', 'mock', '--mhz', '2140', '--details'] + extra)
            connect.assert_not_called()

    def test_skip_missing_symbols_and_unsupported_layout(self):
        x = np.zeros(16380, complex)
        h = dict(layout='FDD', cp='normal', sf=0, sample=13300)
        with patch.object(broadcast, 'native') as native:
            for updates in ({}, {'cp': 'extended'}, {'layout': 'TDD'}, {'sf': 5}):
                self.assertIsNone(broadcast.decode(x, scan.RATE, dict(h, **updates)))
            mib = dict(ports=2, prb=50)
            for pos in (2500, 10000):
                self.assertIsNone(broadcast.decode(x, scan.RATE, dict(h, sf=5, sample=pos), mib))
            native.assert_not_called()

    def test_distinguish_operator_code_and_licence(self):
        info = broadcast.Details()
        m = dict(prb=50, ports=2, phich_ext=0, phich_res=2, sfn=1023, bandwidth_mhz=10)
        si = dict(band=1, plmns=['272-03', '001-099'])
        with patch.object(broadcast, 'decode', side_effect=[
                m, si, dict(m, sfn=0), si, dict(m, ports=4)]):
            for sf in (0, 5, 0, 5):
                info.observe(None, scan.RATE, dict(sf=sf))
            fields = info.fields()
            self.assertEqual(fields['sib1']['operators'], {'272-03': 'eir'})
            self.assertEqual(fields['sib1']['plmns'], si['plmns'])
            self.assertEqual(fields['mib']['hits'], 2)
            self.assertEqual(fields['sib1']['hits'], 2)
            info.observe(None, scan.RATE, dict(sf=0))
            self.assertNotIn('sib1', info.fields())

    def test_phase_tracks_clock_and_restores_receiver(self):
        rx = Mock(retries=0)
        timing = broadcast.CaptureTiming(2000)
        frames = timing.bursts(rx, 4, scan.RATE)
        with patch.object(broadcast, 'monotonic', side_effect=[10., 11.]):
            next(frames)
            timing.update([dict(layout='FDD', cp='normal', sample=7253, cfo_hz=20000)], scan.RATE)
            next(frames)
            frames.close()
        self.assertEqual([x.args[0] for x in rx.command.call_args_list],
                         ['BANDWIDTH 15', 'CAPPHASE FIXED 0', 'CAPPHASE FIXED 998',
                          'CAPPHASE RANDOM', 'BANDWIDTH 12'])

    def test_failed_capture_restores_defaults(self):
        rx = Mock(retries=0)
        rx.capture.side_effect = OSError("receiver timeout")
        with self.assertRaisesRegex(OSError, "timeout"):
            next(broadcast.CaptureTiming(2120).bursts(rx, 1, scan.RATE))
        self.assertEqual([x.args[0] for x in rx.command.call_args_list[-2:]],
                         ['CAPPHASE RANDOM', 'BANDWIDTH 12'])

    def test_recenter_matches_only_same_pci(self):
        a = dict(mhz=2120., pci=0, layout='FDD', cp='normal', inverted=False, repeated=True)
        b = dict(a, pci=2)
        stats = dict(cells=[a, b], retries=0)
        follow = dict(cells=[dict(a, mib=dict(prb=75))], bursts=96, retries=1)
        with patch.object(scan, 'measure', return_value=follow) as measure, redirect_stderr(StringIO()):
            scan.read_details(Mock(), stats, 96)
        self.assertEqual(a['mib'], {'prb': 75})
        self.assertNotIn('mib', b)
        self.assertEqual(stats['detail_bursts'], 96)
        self.assertEqual(stats['retries'], 1)
        self.assertEqual(measure.call_args.args[1], 2120)

    def test_do_not_stitch_bursts_by_default(self):
        data = bytes(scan.SAMPLES * 4)
        self.assertEqual([len(x) for x in scan.recording(BytesIO(data), scan.RATE)], [16380, 16380])
        with self.assertRaises(ValueError):
            list(scan.continuous_recording(BytesIO(data + b'x'), scan.RATE))
        with redirect_stderr(StringIO()) as err, self.assertRaises(SystemExit):
            scan.main(['--input', 'bursts.iq8', '--rate', '40000000', '--details', '--mhz', '2140'])
        self.assertIn('too short', err.getvalue())


@unittest.skipUnless(FIXTURE.is_file() and broadcast.HELPER.is_file(), 'Run native/test.sh')
class DecoderIntegrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        raw = subprocess.check_output([str(FIXTURE)])
        samples = np.frombuffer(raw, np.int16).astype(np.float64).view(complex)
        cls.full_rate = samples.reshape(2, 40000)
        cls.frames = []
        for x in cls.full_rate:
            y = broadcast.resample(x, scan.CHECK_RATE, scan.RATE, 5_200_000)
            y = np.pad(y, (220, 160))
            y *= np.exp(2j*np.pi*18750*np.arange(len(y))/scan.RATE)
            cls.frames.append(np.clip(np.rint(y.view(float)/3), -127, 127).astype(np.int8).tobytes())

    def test_cli_mib_and_si(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)/'test.iq8'
            src.write_bytes(b''.join(self.frames))
            output = StringIO()
            with redirect_stdout(output):
                scan.main(['--input', str(src), '--mhz', '2140', '--details', '--json'])
        cell, = json.loads(output.getvalue())['cells']
        self.assertEqual(cell['pci'], 418)
        self.assertEqual(cell['mib'], dict(prb=50, bandwidth_mhz=10, ports=2, sfn=0,
                                           phich_ext=0, phich_res=2, hits=1))
        self.assertEqual(cell['sib1'], dict(band=1, plmns=['001-01'], hits=1, operators={}))
        self.assertIn('001-01', broadcast.describe(cell))
        self.assertNotIn('Vodafone', broadcast.describe(cell))

    def test_gapless_file_across_window_boundaries(self):
        # Subframes crossing the 1 ms search stride must count just once.
        data = bytes(14400) + self.frames[0] + bytes(127240) + self.frames[1]
        frames = scan.continuous_recording(BytesIO(data), scan.RATE)
        stats = scan.analyze(frames, 2140, (0,), scan.RATE, details=True, continuous=True)
        cell, = stats['cells']
        self.assertEqual((cell['hits'], cell['mib']['hits'], cell['sib1']['hits']), (2, 1, 1))

    def test_inverted_and_off_center(self):
        frames = scan.recording(BytesIO(b''.join(self.frames)), scan.RATE)
        oscillator = np.exp(2j*np.pi*500000*np.arange(scan.SAMPLES)/scan.RATE)
        stats = scan.analyze(((x*oscillator).conj() for x in frames), 2139, (500000,),
                             scan.RATE, details=True)
        cell, = stats['cells']
        self.assertTrue(cell['inverted'])
        self.assertEqual(cell['sib1']['plmns'], ['001-01'])

    def test_continuous_40msps(self):
        a, b = self.full_rate
        x = np.concatenate([a, np.zeros(160000), b])
        iq = np.clip(np.rint(x.view(float)/3), -127, 127).astype(np.int8)
        frames = scan.continuous_recording(BytesIO(iq.tobytes()), scan.CHECK_RATE)
        stats = scan.analyze(frames, 2140, (0,), scan.CHECK_RATE, details=True, continuous=True)
        cell, = stats['cells']
        self.assertEqual(cell['sib1']['plmns'], ['001-01'])

    def test_silence_after_pss_gives_no_mib(self):
        x = next(scan.recording(BytesIO(self.frames[0]), scan.RATE))
        x[8250:] = 0
        stats = scan.analyze([x], 2140, (0,), scan.RATE, details=True)
        cell, = stats['cells']
        self.assertNotIn('mib', cell)
        self.assertNotIn('sib1', cell)
