# SPDX-License-Identifier: AGPL-3.0-or-later
"""Adapt one LTE FDD normal-CP capture to NoModem's native broadcast decoders."""
from pathlib import Path
from time import monotonic
import json
import struct
import subprocess

import numpy as np


HELPER = Path(__file__).resolve().parents[2] / '.build' / 'esp32-scan' / 'broadcast'
WIDTH = {6: 1.4, 15: 3, 25: 5, 50: 10, 75: 15, 100: 20}
# Useful PSS start in FDD subframes 0 and 5, measured at 15.36 MS/s.
PSS = 6656
GRID = 15_360_000


def frame_start(hit, rate):
    return hit['sample'] - PSS * rate / GRID


def resample(iq, rate, target, bandwidth):
    """Band-limited conversion within one capture. Never join separate bursts."""
    # Keep a 200 us guard between periodic copies on both FFT grids.
    block = rate // 5000
    size = ((len(iq) + 2 * block - 1) // block) * block
    start = block
    raw = np.fft.fft(np.pad(iq, (start, size-start-len(iq))))
    out = np.zeros(size * target // rate, complex)
    k = min(round(bandwidth * size / rate), (min(len(out), size) - 1) // 2)
    out[:k+1] = raw[:k+1]
    out[-k:] = raw[-k:]
    first = start * target // rate
    return np.fft.ifft(out)[first:first+len(iq)*target//rate] * (target / rate)


def refine(iq, rate, start):
    """Use cyclic prefixes to refine the PSS frequency estimate inside one burst."""
    x = resample(iq, rate, GRID, 4_500_000)
    offs = np.arange(14) * 1096 + (np.arange(14) >= 7) * 8
    # Stay inside the prefix despite the PSS timing quantization and multipath.
    k = (round(start * GRID / rate) + offs[:, None] + np.arange(23, 63)).ravel()
    k = k[(k >= 0) & (k + 1024 < len(x))]
    if len(k) < 120:
        return 0.
    a, b = x[k], x[k+1024]
    cross = np.vdot(a, b)
    if abs(cross)**2 < .25 * np.vdot(a, a).real * np.vdot(b, b).real:
        return 0.
    delta = np.angle(cross) * 15000 / (2 * np.pi)
    return delta if abs(delta) < 2500 else 0.


def native(x, pci, start, mib):
    # ESP-SDR receive words are signed 10-bit I above signed 10-bit Q.
    rms = np.std(x)
    if not np.isfinite(rms) or rms < 1e-6:
        return None
    samples = np.rint(x.view(np.float64).reshape(-1, 2) * (90 / rms))
    pair = np.clip(samples, -511, 511).astype(np.int32) & 1023
    words = (pair[:, 0] << 10) | pair[:, 1]
    info = [mib[k] for k in ('prb', 'ports', 'phich_ext', 'phich_res')] if mib else [0]*4
    header = struct.pack('=7i', pci, len(words), start, *info)
    proc = subprocess.run([str(HELPER)], input=header+words.tobytes(), stdout=subprocess.PIPE)
    if proc.returncode:
        raise OSError(f'LTE decoder exited with status {proc.returncode}')
    return json.loads(proc.stdout) if proc.stdout else None


def decode(iq, rate, hit, mib=None):
    """Read PBCH in sf0 or SI-RNTI in sf5. Report only CRC-accepted blocks."""
    if hit['layout'] != 'FDD' or hit['cp'] != 'normal' or hit['sf'] not in (0, 5):
        return None
    start = frame_start(hit, rate)
    if hit['sf'] == 0:
        mib = None
        if start + 7760 * rate / GRID < 0 or start + 12072 * rate / GRID > len(iq):
            return None
    elif (not mib or mib['ports'] not in (2, 4) or mib['prb'] not in (50, 75, 100)
          or start < -rate/1e6 or start + rate/1000 > len(iq) + rate/1e6):
        return None
    # Limit work and native input to one subframe with a little guard time.
    left = max(0, round(start - rate * 12e-6))
    iq = iq[left:left+int(rate*0.001023)]
    start -= left
    iq = np.asarray(iq, dtype=np.complex128)
    if hit['inverted']:
        iq = iq.conj()
    phase = (-2j * np.pi / rate) * np.arange(len(iq))
    base = (iq-iq.mean()) * np.exp(phase * (hit['offset_hz'] + hit['cfo_hz']))
    base *= np.exp(phase * refine(base, rate, start))
    wide = mib and mib['prb'] > 50
    target = 40_000_000 if wide else 16_000_000
    if rate != target:
        # Never extrapolate missing outer tones when fitting a 16 MS/s
        # snapshot to the wide decoder's 40 MS/s input clock.
        base = resample(base, rate, target, min(rate/2, 9_100_000 if wide else 5_000_000))
    # A few samples inside the guard interval allow for PSS timing error.
    pos = round((start/rate - 0.4e-6) * (target if wide else GRID))
    if mib:
        pos = max(0, pos)
    if pos < -7760 or pos > len(base):
        return None
    data = native(base, hit['pci'], pos, mib)
    if data:
        if not mib:
            data['bandwidth_mhz'] = WIDTH[data['prb']]
        elif data['band'] == 64:
            # sib1_cell stops before the extended frequency band indicator.
            data['band'] = None
    return data


# Irish MNCs, ITU E.212, Annex to Operational Bulletin 1280, p. 32.
# Always retain the original PLMN, including two- versus three-digit MNCs.
OPERATORS = {'272-01': 'Vodafone Ireland', '272-02': 'Three Ireland',
             '272-03': 'eir', '272-05': 'Three Ireland', '272-07': 'eir',
             '272-08': 'eir', '272-17': 'Three Ireland'}


class Details:
    """Collect consistent MIB and SIB1 results for a single carrier and PCI."""

    def __init__(self):
        self.mib = self.sib1 = None
        self.mib_hits = self.sib1_hits = 0

    def observe(self, iq, rate, hit):
        block = decode(iq, rate, hit, self.mib)
        if not block:
            return
        if hit['sf'] == 0:
            # Frame numbers advance between captures. Never retain a network
            # identity across a change of cell configuration.
            if self.mib and any(block[k] != self.mib[k] for k in block if k != 'sfn'):
                self.mib_hits = self.sib1_hits = 0
                self.sib1 = None
            self.mib = block
            self.mib_hits += 1
        else:
            if block != self.sib1:
                self.sib1 = block
                self.sib1_hits = 0
            self.sib1_hits += 1

    def fields(self):
        out = {}
        if self.mib:
            out['mib'] = dict(self.mib, hits=self.mib_hits)
        if self.sib1:
            codes = self.sib1['plmns']
            out['sib1'] = dict(self.sib1, hits=self.sib1_hits,
                               operators={c: OPERATORS[c] for c in codes if c in OPERATORS})
        return out


class CaptureTiming:
    """Place a whole subframe inside one 1.024 ms capture, without joining bursts."""

    def __init__(self, center):
        self.center = center
        self.reference = None

    def update(self, hits, rate):
        # The strongest sync on this carrier anchors the board's 1 ms timer.
        for h in hits:
            if h['layout'] == 'FDD' and h['cp'] == 'normal':
                phase = self.phase + frame_start(h, rate) * 1e6 / rate
                ppm = h['cfo_hz'] / self.center
                self.reference = self.tick, phase, ppm
                break

    def bursts(self, rx, count, rate):
        try:
            rx.command('BANDWIDTH 15', 'OK')
            for i in range(count):
                self.tick = monotonic()
                # Sweep until locked, then allow 12 us on each side and
                # predict clock drift from the observed frequency offset.
                self.phase = i * 377 % 1000
                if self.reference:
                    then, phase, ppm = self.reference
                    age = self.tick - then
                    if age < 5:
                        self.phase = round(phase - age * ppm - 12) % 1000
                rx.command(f'CAPPHASE FIXED {self.phase}', 'OK')
                before = rx.retries
                x = rx.capture(rate)
                recovered = rx.retries != before
                if recovered:
                    # Recovery configures random phase and the default filter.
                    rx.command('BANDWIDTH 15', 'OK')
                yield x
                if recovered:
                    self.reference = None
        finally:
            rx.command('CAPPHASE RANDOM', 'OK')
            rx.command('BANDWIDTH 12', 'OK')


def describe(cell):
    if 'mib' not in cell:
        return 'No MIB decoded'
    m = cell['mib']
    line = (f"MIB ×{m['hits']}  {m['bandwidth_mhz']} MHz  {m['ports']} ports  SFN {m['sfn']}")
    if 'sib1' not in cell:
        return line + '  No SIB1 decoded'
    si = cell['sib1']
    labels = [f"{c} {si['operators'].get(c, '')}".strip() for c in si['plmns']]
    band = f"B{si['band']}" if si['band'] else "extended band"
    return line + f"  SIB1 ×{si['hits']}  {band}  " + ', '.join(labels)
