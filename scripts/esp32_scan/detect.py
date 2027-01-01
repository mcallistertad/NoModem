# SPDX-License-Identifier: AGPL-3.0-or-later
"""Receive-only LTE cell search on one contiguous burst, TS 36.211 §6.11.

Use a 1.92 MS/s grid: 128 samples per useful OFDM symbol and integer
spacings for all four SSS/PSS layouts. A burst can miss the 5 ms sync
period entirely. Never concatenate independent bursts or infer a cell
from a PSS peak alone.
"""
from functools import lru_cache

import numpy as np


_FS = 1_920_000
_FFT = 128
_STEP = 5_000
_TONES = np.r_[-31:0, 1:32]
_LAYOUTS = (("FDD", "normal", 137), ("FDD", "extended", 160),
            ("TDD", "normal", 412), ("TDD", "extended", 480))
# Same acceptance criteria as apps/cell_scan/main/cell_search.h and sss.c.
_MIN_PSS = 0.30
_MIN_SSS = 0.40


def _pss():
    # Omit the middle of the length-63 Zadoff-Chu sequence (DC).
    n = _TONES + 31
    roots = np.array([25, 29, 34])[:, None]
    d = np.exp(-1j * np.pi * roots * n * (n + 1) / 63)
    bins = np.zeros((3, _FFT), dtype=complex)
    bins[:, _TONES] = d
    refs = np.fft.ifft(bins) * np.sqrt(_FFT / 62)
    # Conjugating the waveform exchanges roots 29 and 34. Only 25
    # requires a fourth reference to support inverted receivers.
    return d, np.vstack((refs, refs[0].conj()))


_PSS, _REFS = _pss()


@lru_cache(maxsize=3)
def _sss(nid2):
    """Both frame halves for every cell group, in order (group, half)."""
    def sequence(*taps):
        x = [0, 0, 0, 0, 1]
        for i in range(26):
            x.append(sum(x[i + t] for t in taps) % 2)
        return 1 - 2 * np.array(x)

    s, c, z = sequence(0, 2), sequence(0, 3), sequence(0, 1, 2, 4)
    group = np.arange(168)
    q1 = group // 30
    q = (group + q1 * (q1 + 1) // 2) // 30
    m = group + q * (q + 1) // 2
    m0 = m % 31
    m1 = (m0 + m // 31 + 1) % 31
    first = np.column_stack((m0, m1)).reshape(-1, 1)
    other = np.column_stack((m1, m0)).reshape(-1, 1)
    k = np.arange(31)
    refs = np.empty((336, 62))
    refs[:, 0::2] = s[(k + first) % 31] * c[(k + nid2) % 31]
    refs[:, 1::2] = (s[(k + other) % 31] * c[(k + nid2 + 3) % 31]
                     * z[(k + first % 8) % 31])
    return refs


@lru_cache(maxsize=4)
def _filters(n, shifts):
    # All 5 kHz shifts are exact FFT bins. Fold the PSS and offset search
    # into one bank of matched filters shared by all nearby carriers.
    bank = np.fft.fft(_REFS, n).conj()
    bins = np.arange(-shifts, shifts + 1) * (n * _STEP // _FS)
    return bank[:, (np.arange(n) - bins[:, None]) % n]


def _peaks(spec, valid, shifts, diagnostics):
    """Window-power-normalized PSS correlations at every lag."""
    x = np.fft.ifft(spec)[:valid]
    energy = np.cumsum(np.r_[0., np.abs(x) ** 2])
    power = energy[_FFT:] - energy[:-_FFT]
    power[power <= power.max() * 1e-5] = np.inf
    corr = np.fft.ifft(_filters(len(spec), shifts) * spec)
    metric = np.abs(corr[..., :len(power)]) ** 2 / power
    best = float(metric.max())
    diagnostics["best_pss"] = max(diagnostics["best_pss"], best)
    if best < _MIN_PSS:
        return
    # Keep local maxima including weaker peaks. The largest PSS can be
    # a frequency-shifted alias of the right one with different timing.
    for root, freq, pos in zip(*np.where(metric >= _MIN_PSS)):
        score = metric[root, freq, pos]
        patch = metric[root, max(0, freq - 1):freq + 2, max(0, pos - 1):pos + 2]
        if score < patch.max():
            continue
        cfo = (freq - shifts) * _STEP
        t = np.arange(_FFT) / _FS
        matched = x[pos:pos + _FFT] * _REFS[root].conj() * np.exp(-2j * np.pi * cfo * t)
        # Phase drift from the first to the second half of the reference.
        a, b = matched.reshape(2, -1).sum(axis=1)
        fine = np.angle(b * a.conjugate()) * 15_000 / np.pi
        fine = np.clip(fine, -_STEP, _STEP) if shifts else 0
        peak = abs(np.sum(matched * np.exp(-2j * np.pi * fine * t))) ** 2 / power[pos]
        if peak < score:
            fine, peak = 0.0, score
        diagnostics["best_pss"] = max(diagnostics["best_pss"], float(peak))
        yield x, int(root), int(pos), float(cfo + fine), float(peak)


def _identify(x, pos, nid2, cfo, diagnostics):
    layouts = [layout for layout in _LAYOUTS if layout[2] <= pos]
    if not layouts:
        return None
    start = pos - np.array([0] + [layout[2] for layout in layouts])
    symbol = x[start[:, None] + np.arange(_FFT)]
    symbol *= np.exp(-2j * np.pi * cfo * np.arange(_FFT) / _FS)
    tones = np.fft.fft(symbol)[:, _TONES]
    # Estimate the channel from the PSS, smoothing over nearby tones to
    # attenuate noise. Compare each SSS with that channel times its
    # sequence, ignoring the unknown phase common to the whole symbol.
    channel = tones[0] * _PSS[nid2].conj()
    channel = np.convolve(np.pad(channel, 2, mode="edge"), [1, 2, 3, 2, 1], mode="valid")
    z = tones[1:] * channel.conj()
    power = np.sum(np.abs(channel) ** 2) * np.sum(np.abs(tones[1:]) ** 2, axis=1)
    power[power == 0] = np.inf
    corr = np.einsum("lk,gk->lg", z, _sss(nid2))
    scores = np.abs(corr) ** 2 / power[:, None]
    layout, seq = np.unravel_index(scores.argmax(), scores.shape)
    best = float(scores[layout, seq])
    diagnostics["best_sss"] = max(diagnostics["best_sss"], best)
    scores[layout, seq] = 0
    second = float(scores.max())
    if best < _MIN_SSS or best < 1.8 * second:
        return None
    duplex, cp, _ = layouts[layout]
    return dict(pci=int(3 * (seq // 2) + nid2), nid2=nid2, sf=int(5 * (seq % 2)),
                layout=duplex, cp=cp, sss=best, second=second)


def detect(iq, sample_rate, *, offsets_hz=(0,), max_cfo_hz=50_000, diagnostics=None):
    """Find LTE sync pairs in complex samples or interleaved signed 8-bit I,Q bytes.

    Frequencies are in Hz. Supply the nominal carrier offsets from the
    receiver LO. For an inverted receiver both offset_hz and residual
    cfo_hz still use the physical RF sign. sample is the PSS useful start
    in input samples. pss, sss and second are normalized power scores.
    """
    if diagnostics is None:
        diagnostics = {}
    diagnostics.update(best_pss=0.0, best_sss=0.0)
    if sample_rate < _FS or sample_rate % _STEP:
        raise ValueError("sample_rate must be a multiple of 5000 Hz, at least 1.92 MHz")
    if not 0 <= max_cfo_hz <= 100_000:
        raise ValueError("Use offsets_hz to search beyond ±100 kHz")
    if isinstance(iq, (bytes, bytearray, memoryview)):
        pairs = np.frombuffer(iq, dtype=np.int8).reshape(-1, 2)
        iq = pairs[:, 0] + 1j * pairs[:, 1]
    iq = np.asarray(iq)
    if iq.ndim != 1 or not np.iscomplexobj(iq):
        raise ValueError("Expected 1-D complex samples or interleaved signed 8-bit IQ bytes")
    valid = int(len(iq) * _FS // sample_rate)
    if valid < _FFT:
        return []

    # Zero pad for integer bins on the raster. Crop once per nominal
    # channel, with enough passband for all 62 tones and the offset.
    block = int(sample_rate // _STEP)
    blocks = (len(iq) + block - 1) // block
    n = blocks * (_FS // _STEP)
    raw = np.fft.fft(iq - iq.mean(), blocks * block)
    width = 480_000 + max_cfo_hz
    k = np.arange(-int(width * blocks // _STEP), int(width * blocks // _STEP) + 1)
    shifts = int(np.ceil(max_cfo_hz / _STEP))
    centers = {}
    for offset in offsets_hz:
        if abs(offset) + width > sample_rate / 2:
            continue
        for sign in (1, -1):
            centers.setdefault(sign * float(offset), set()).add(sign)
    found = {}
    for center, signs in centers.items():
        spec = np.zeros(n, dtype=complex)
        bin0 = round(center * blocks / _STEP)
        spec[k] = raw[k + bin0]
        rounding = bin0 * _STEP / blocks - center
        for x, root, pos, freq, pss in _peaks(spec, valid, shifts, diagnostics):
            residual = freq + rounding
            if abs(residual) > max_cfo_hz:
                continue
            for sign in signs:
                nid2 = root if sign == 1 else 3 - root
                if nid2 > 2:
                    continue
                hit = _identify(x if sign == 1 else x.conj(), pos, nid2, freq * sign, diagnostics)
                if hit is None:
                    continue
                offset = sign * center
                hit.update(offset_hz=offset, cfo_hz=sign * residual, inverted=sign < 0,
                           pss=pss, sample=round(pos * sample_rate / _FS))
                key = (offset, hit["pci"])
                if key not in found or hit["sss"] > found[key]["sss"]:
                    found[key] = hit
    return sorted(found.values(), key=lambda h: h["sss"], reverse=True)
