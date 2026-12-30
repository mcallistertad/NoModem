# SPDX-License-Identifier: AGPL-3.0-or-later
"""Offline sync fixtures. No radio, recording, or network connection needed."""
import json
import unittest

import numpy as np

if __package__:
    from .detect import detect
else:
    from detect import detect


# Fixed reference SSS vectors, using the TS 36.211 §6.11.2 recurrence
# in apps/cell_scan/main/sss.c. Bit k set means tone k is -1.
_SSS = {(0, 0): 0x21D0935BF10BF208, (1, 5): 0x287CAE5CFEE8F6A2,
        (358, 0): 0x1637AE3002304BFA, (503, 5): 0x2D1CDC1AAF5A0C3D}


def burst(pci, sf, lead, hz, *, rate=16_000_000, inverted=False, pss_only=False):
    """Synthesize in continuous time, with the lead expressed in LTE Ts."""
    rng = np.random.default_rng(42)
    n = 16_380
    time = np.arange(n) / rate
    signal = np.zeros(n, dtype=complex)
    root = [25, 29, 34][pci % 3]
    pss = [np.exp(-1j * np.pi * ((root * k * (k + 1)) % 126) / 63)
           for k in range(63) if k != 31]
    sss = [-1 if _SSS[pci, sf] & (1 << k) else 1 for k in range(62)]
    for delta, values in ((0, pss), (lead, sss)):
        if delta and pss_only:
            continue
        t = time - 9100.4 / rate + delta / 30_720_000
        mask = (t >= -144 / 30_720_000) & (t < 1 / 15_000)
        for k, value in zip([j for j in range(-31, 32) if j], values):
            signal[mask] += value * np.exp(2j * np.pi * k * 15_000 * t[mask])
    signal += 0.3j * np.roll(signal, 10)
    signal *= np.exp(2j * np.pi * hz * time)
    signal += 3 - 1j + rng.normal(size=n) + 1j * rng.normal(size=n)
    return signal.conj() if inverted else signal


class DetectorTests(unittest.TestCase):
    def test_cells(self):
        for pci, sf, lead, duplex, cp, rate, inverted, offset, cfo in (
            (0, 0, 2192, 'FDD', 'normal', 16_000_000, False, 0, -23800),
            (1, 5, 2560, 'FDD', 'extended', 40_000_000, True, 300_000, 47300),
            (358, 0, 6592, 'TDD', 'normal', 16_000_000, False, -200_000, 0),
            (503, 5, 7680, 'TDD', 'extended', 16_000_000, True, 0, -35000),
            (503, 5, 2192, 'FDD', 'normal', 80_000_000, False, 0, 1500),
        ):
            with self.subTest(pci=pci, rate=rate):
                x = burst(pci, sf, lead, offset + cfo, rate=rate, inverted=inverted)
                iq = np.clip(np.round(3 * x.view(float)), -128, 127).astype(np.int8).tobytes()
                diag = {}
                hits = detect(iq, rate, offsets_hz=range(-300_000, 300_001, 100_000), diagnostics=diag)
                json.dumps([hits, diag], allow_nan=False)
                self.assertEqual(len(hits), 1)
                hit = hits[0]
                self.assertEqual((hit["pci"], hit["sf"], hit["inverted"]), (pci, sf, inverted))
                self.assertEqual((hit["layout"], hit["cp"]), (duplex, cp))
                self.assertEqual(hit["offset_hz"], offset)
                self.assertAlmostEqual(hit["cfo_hz"], cfo, delta=1500)
                self.assertAlmostEqual(hit["sample"], 9100, delta=0.6e-6 * rate)

    def test_weak_multipath(self):
        x = burst(358, 0, 2192, 18_200)
        rng = np.random.default_rng(349)
        x += 22 * (rng.normal(size=len(x)) + 1j * rng.normal(size=len(x)))
        self.assertEqual([h["pci"] for h in detect(x, 16_000_000)], [358])

    def test_unconfirmed(self):
        diag = {}
        x = burst(1, 5, 2192, 0, pss_only=True)
        self.assertEqual(detect(x, 16_000_000, diagnostics=diag), [])
        self.assertGreater(diag["best_pss"], 0.5)
        for data in (b"", bytes(256), bytes(32760), np.full(16_380, 7j)):
            self.assertEqual(detect(data, 16_000_000), [])
        noise = np.random.default_rng(75)
        for _ in range(10):
            self.assertEqual(detect(noise.bytes(32760), 16_000_000), [])


if __name__ == "__main__":
    unittest.main()
