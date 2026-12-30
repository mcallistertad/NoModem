# SPDX-License-Identifier: AGPL-3.0-or-later
"""Offline NR synchronization checks, without receiver hardware."""
import json
import unittest

import numpy as np

if __package__:
    from .nr import band_points, detect
else:
    from nr import band_points, detect


# Reference masks from the shift-register recurrence in apps/cell_scan/main
# (pss.c and nr.c). Bit i set represents -1 on SSB subcarrier 56 + i.
_MASKS = {
    0: (0x42AFA51B8FE1DE592044C5D6C19A9CF6, 0x77223051F3CF5B425FE8C05719510400),
    4: (0x5D6C19A9CF6855F4A371FC3BCB240898, 0x7B1893857AD2944C254AF445B32FFB64),
    377: (0x43BCB240898BAD833539ED0ABE946E3F, 0x5C5ED5082B40F62F2EB18EBA3973EE80),
    1007: (0x43BCB240898BAD833539ED0ABE946E3F, 0x02117A44F6C16AD12D5DA7C56A3F693D),
}


def burst(pci, scs_khz, hz, *, rate=16_000_000, inverted=False, pss_only=False):
    rng = np.random.default_rng(16)
    n = 16_380
    time = np.arange(n) / rate
    signal = np.zeros(n, dtype=complex)
    spacing = scs_khz * 1000
    for i, mask in enumerate(_MASKS[pci]):
        if i and pss_only:
            continue
        t = time - 5023.6 / rate - i * 2 * 2192 / (2048 * spacing)
        inside = (t >= -144 / (2048 * spacing)) & (t < 1 / spacing)
        for k in range(127):
            sign = -1 if mask & (1 << k) else 1
            signal[inside] += sign * np.exp(2j * np.pi * (k - 64) * spacing * t[inside] + 1.7j * i)
    signal += 0.3j * np.roll(signal, 6)
    signal *= np.exp(2j * np.pi * hz * time)
    signal += 8 - 3j + 6 * (rng.normal(size=n) + 1j * rng.normal(size=n))
    return signal.conj() if inverted else signal


class NRTests(unittest.TestCase):
    def test_rasters(self):
        for band, first, last, count in (
            (1, 2_112_050_000, 2_167_450_000, 141),
            (3, 1_850_450_000, 1_877_050_000, 69),
            (7, 2_622_050_000, 2_687_050_000, 165),
        ):
            points = band_points(band)
            self.assertEqual((points[0], points[-1], len(points)), (first, last, count))
            self.assertEqual(set(np.diff(points)), {100_000, 1_000_000})
        with self.assertRaises(ValueError):
            band_points(99)

    def test_cells(self):
        for pci, spacing, inverted, offset, cfo in (
            (0, 15, False, 0, 0),
            (4, 15, True, 2_050_000, -43_700),
            (377, 30, False, -1_750_000, 16_900),
            (1007, 30, True, 0, -31_500),
        ):
            with self.subTest(pci=pci):
                x = burst(pci, spacing, offset + cfo, inverted=inverted)
                iq = np.clip(np.round(2 * x.view(float)), -128, 127).astype(np.int8).tobytes()
                diag = {}
                hits = detect(iq, 16_000_000, offsets_hz=(0, 2_050_000, -1_750_000),
                              scs_khz=spacing, diagnostics=diag)
                json.dumps([hits, diag], allow_nan=False)
                self.assertEqual(len(hits), 1)
                hit = hits[0]
                self.assertEqual((hit["pci"], hit["inverted"]), (pci, inverted))
                self.assertEqual(hit["offset_hz"], offset)
                self.assertAlmostEqual(hit["cfo_hz"], cfo, delta=1500)
                self.assertAlmostEqual(hit["sample"], 5024, delta=8)

    def test_short_burst_at_40_msps(self):
        x = burst(377, 15, 2_066_000, rate=40_000_000)
        offsets = [f - 2_110_000_000 for f in band_points(1)[:3]]
        hits = detect(x, 40_000_000, offsets_hz=offsets)
        self.assertEqual([(h["offset_hz"], h["pci"]) for h in hits], [(2_050_000, 377)])

    def test_no_pair(self):
        diag = {}
        x = burst(4, 15, 0, pss_only=True)
        self.assertEqual(detect(x, 16_000_000, diagnostics=diag), [])
        self.assertGreater(diag["best_pss"], 0.5)
        for data in (b"", bytes(256), bytes(32760), np.full(16_380, 7j)):
            self.assertEqual(detect(data, 16_000_000), [])
        noise = np.random.default_rng(129)
        for _ in range(10):
            self.assertEqual(detect(noise.bytes(32760), 16_000_000), [])


if __name__ == "__main__":
    unittest.main()
