# SPDX-License-Identifier: AGPL-3.0-or-later
"""Receive-only 5G NR synchronization search on a single contiguous IQ burst.

TS 38.211 §7.4.2 and §7.4.3. The PSS and SSS use 127 of the 240 SSB
subcarriers, in OFDM symbols 0 and 2. A match identifies the physical
cell ID. This detector does not decode PBCH or validate a MIB.
"""
from functools import lru_cache

import numpy as np


# GSCN ranges for 15 kHz SCS (38.101-1 table 5.4.3.3-1).
_RASTERS = {1: (5279, 5419), 3: (4517, 4693), 7: (6554, 6718)}
_FFT = 192
_SSS_DELAY = 411  # 2 * 192 * (1 + 144 / 2048) with normal CP
_TONES = np.arange(-64, 63)
_STEP = 5_000
_LIMIT = 50_000


def band_points(band):
    """SSB reference frequencies in Hz, clipped to the board's lower limit."""
    if band not in _RASTERS:
        raise ValueError("Supported NR bands are n1, n3, and n7")
    first, last = _RASTERS[band]
    points = []
    for gscn in range(first, last + 1):
        n = (gscn + 1) // 3
        m = 3 + 2 * (gscn - 3 * n)
        freq = n * 1_200_000 + m * 50_000
        if freq >= 1_850_000_000:
            points.append(freq)
    return tuple(points)


def _sequence(tap, initial):
    x = list(initial)
    for i in range(120):
        x.append(x[i] ^ x[i + tap])
    return 1 - 2 * np.array(x)


_PSS = np.stack([np.roll(_sequence(4, (0, 1, 1, 0, 1, 1, 1)), -43 * n) for n in range(3)])


@lru_cache(maxsize=3)
def _sss(nid2):
    x0 = _sequence(4, (1, 0, 0, 0, 0, 0, 0))
    x1 = _sequence(1, (1, 0, 0, 0, 0, 0, 0))
    group = np.arange(336)[:, None]
    k = np.arange(127)
    return (x0[(k + 15 * (group // 112) + 5 * nid2) % 127]
            * x1[(k + group % 112) % 127])


@lru_cache(maxsize=4)
def _filters(n, scs):
    # A shift by one bin of the search grid equals an integer number of
    # bins in the block FFT. Reuse the same bank at every SSB frequency.
    bins = np.zeros((3, _FFT))
    bins[:, _TONES] = _PSS
    refs = np.fft.ifft(bins) * np.sqrt(_FFT / 127)
    bank = np.fft.fft(refs, n).conj()
    steps = np.arange(-_LIMIT, _LIMIT + 1, _STEP if scs == 15_000 else 2 * _STEP)
    shift = steps * n // (scs * _FFT)
    return refs, steps, bank[:, (np.arange(n) - shift[:, None]) % n]


def _identify(x, pos, nid2, phase, diagnostics):
    if pos + _SSS_DELAY + _FFT > len(x):
        return None
    windows = pos + np.array([[0], [_SSS_DELAY]]) + np.arange(_FFT)
    primary, secondary = np.fft.fft(x[windows] * phase)[:, _TONES]
    # The channel is shared by the two symbols, up to a common phase.
    # Average nearby PSS estimates before matching all 336 SSS groups.
    h = np.convolve(primary * _PSS[nid2], np.ones(17), mode="same")
    energy = np.sum(abs(h) ** 2) * np.sum(abs(secondary) ** 2)
    if not energy:
        return None
    corr = np.einsum("gk,k->g", _sss(nid2), secondary * h.conj())
    score = abs(corr) ** 2 / energy
    group = int(score.argmax())
    best = float(score[group])
    diagnostics["best_sss"] = max(diagnostics["best_sss"], best)
    score[group] = 0
    second = float(score.max())
    # No PBCH CRC, so require a strong SSS and a clear runner-up margin.
    if best < 0.25 or best < 1.8 * second:
        return None
    return dict(pci=3 * group + nid2, nid2=nid2, layout="NR", cp="normal",
                sss=best, second=second)


def _search(spec, valid, scs, diagnostics):
    x = np.fft.ifft(spec)[:valid]
    total = np.cumsum(np.r_[0., abs(x) ** 2])
    energy = total[_FFT:] - total[:-_FFT]
    energy[energy <= energy.max() * 1e-5] = np.inf
    refs, steps, bank = _filters(len(spec), scs)
    corr = np.fft.ifft(bank * spec)
    metric = abs(corr[..., :len(energy)]) ** 2 / energy
    diagnostics["best_pss"] = max(diagnostics["best_pss"], float(metric.max()))
    t = np.arange(_FFT) / (_FFT * scs)
    for root, shift, pos in zip(*np.where(metric >= 0.12)):
        score = metric[root, shift, pos]
        patch = metric[root, max(0, shift - 1):shift + 2, max(0, pos - 1):pos + 2]
        if score < patch.max():
            continue
        # Residual phase slope over the two halves of the PSS.
        cfo = steps[shift]
        matched = x[pos:pos + _FFT] * refs[root].conj()
        a, b = (matched * np.exp(-2j * np.pi * cfo * t)).reshape(2, -1).sum(axis=1)
        fine = np.angle(b * a.conjugate()) * scs / np.pi
        cfo += np.clip(fine, -scs / 3, scs / 3)
        phase = np.exp(-2j * np.pi * cfo * t)
        peak = float(abs(np.sum(matched * phase)) ** 2 / energy[pos])
        if peak < score:
            cfo, peak = steps[shift], float(score)
            phase = np.exp(-2j * np.pi * cfo * t)
        diagnostics["best_pss"] = max(diagnostics["best_pss"], peak)
        hit = _identify(x, int(pos), int(root), phase, diagnostics)
        if hit is not None:
            yield hit, float(cfo), int(pos), peak


def detect(iq, sample_rate, *, offsets_hz=(0,), scs_khz=15, diagnostics=None):
    """Find SSB sync pairs in complex IQ or interleaved signed 8-bit IQ bytes.

    Nominal SSB offsets are relative to the receiver LO. Residual CFO is
    relative to each nominal offset, with physical RF sign even for
    inverted IQ. sample is the PSS useful start in raw complex samples.
    """
    if diagnostics is None:
        diagnostics = {}
    diagnostics.update(best_pss=0.0, best_sss=0.0)
    if scs_khz not in (15, 30):
        raise ValueError("NR synchronization requires 15 or 30 kHz spacing")
    scs = int(scs_khz * 1000)
    fs = _FFT * scs
    if sample_rate < fs or sample_rate % _STEP:
        raise ValueError(f"Use a sample rate of at least {fs} Hz in 5 kHz steps")
    if isinstance(iq, (bytes, bytearray, memoryview)):
        pairs = np.frombuffer(iq, dtype=np.int8).reshape(-1, 2)
        iq = pairs[:, 0] + 1j * pairs[:, 1]
    iq = np.asarray(iq)
    if iq.ndim != 1 or not np.iscomplexobj(iq):
        raise ValueError("Expected 1-D complex samples or interleaved signed 8-bit IQ bytes")
    valid = int(len(iq) * fs // sample_rate)
    if valid < _FFT:
        return []

    block = int(sample_rate // _STEP)
    blocks = (len(iq) + block - 1) // block
    n = blocks * (fs // _STEP)
    raw = np.fft.fft(iq - iq.mean(), blocks * block)
    width = 64 * scs + _LIMIT
    bins = width * blocks // _STEP
    k = np.arange(-bins, bins + 1)
    found = {}
    for offset in offsets_hz:
        offset = float(offset)
        if abs(offset) + width > sample_rate / 2:
            continue
        center = round(offset * blocks / _STEP)
        rounding = center * _STEP / blocks - offset
        for sign in (1, -1):
            # Conjugating IQ mirrors the spectrum. Work in physical
            # frequency order before searching the three PSS roots.
            spec = np.zeros(n, dtype=complex)
            chunk = raw[(sign * (center + k)) % len(raw)]
            spec[k] = chunk if sign == 1 else chunk.conj()
            for hit, cfo, pos, pss in _search(spec, valid, scs, diagnostics):
                if abs(cfo + rounding) > _LIMIT:
                    continue
                hit.update(offset_hz=offset, cfo_hz=cfo + rounding, inverted=sign < 0,
                           pss=pss, scs_khz=int(scs_khz), sample=round(pos * sample_rate / fs))
                key = (offset, hit["pci"])
                if key not in found or hit["sss"] > found[key]["sss"]:
                    found[key] = hit
    return sorted(found.values(), key=lambda h: h["sss"], reverse=True)
