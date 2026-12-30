#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Search for broadcast cell synchronization on an original ESP32 or in IQ8."""
import argparse
import json
import math
import sys
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing, nullcontext
from functools import partial
from pathlib import Path
from statistics import median

import numpy as np

if __package__:
    from .detect import detect
    from .receiver import CHECK_RATE, RATE, SAMPLES, connect
else:
    from detect import detect
    from receiver import CHECK_RATE, RATE, SAMPLES, connect

# Downlink ranges in MHz, upper edge exclusive. Only the upper part of B3
# is within ESP-SDR's measured tuning range on the original ESP32.
BANDS = {1: (2110, 2170), 3: (1850, 1880), 7: (2620, 2690)}
RASTER = 100_000


def plan(band, mhz, span, replay=False, nr_points=None):
    """Group nominal centers by integer tuner MHz. Never merge separate bursts."""
    if band is not None:
        lo, hi = BANDS[band]
        # Ten MHz per tune leaves margin inside the 12 MHz analog filter.
        for start in range(lo, hi, 10):
            center = start + 5
            if nr_points is None:
                offsets = range(-5_000_000, 5_000_000, RASTER)
            else:
                offsets = [f - center * 1_000_000 for f in nr_points
                           if start * 1_000_000 <= f < (start + 10) * 1_000_000]
            if offsets:
                yield center, offsets
    else:
        center = mhz if replay else round(mhz)
        offset = round((mhz - center) * 1e6)
        radius = round(span * 5) * RASTER
        yield center, range(offset - radius, offset + radius + 1, RASTER)


def recording(stream, rate):
    """Keep 16 and 40 MS/s hardware bursts separate, even at the higher rate."""
    size = 2 * (SAMPLES if rate in (RATE, CHECK_RATE) else round(SAMPLES * rate / RATE))
    while True:
        data = stream.read(size)
        if len(data) % 2:
            raise ValueError("IQ8 file ends with an incomplete I,Q pair")
        if len(data) < size:
            return
        yield np.frombuffer(data, np.int8).astype(np.float32).view(np.complex64)


def live_bursts(rx, rate, count):
    # Overlap one UART transfer with the Mac's DSP work. No unbounded queue
    # and only one owner of the serial port, including during interruption.
    with ThreadPoolExecutor(max_workers=1) as worker:
        pending = worker.submit(rx.capture, rate)
        for i in range(count):
            iq = pending.result()
            if i + 1 < count:
                pending = worker.submit(rx.capture, rate)
            yield iq


def analyze(bursts, center, offsets, rate, progress=False, detector=detect):
    """Count one hit per cell per burst and distinguish single observations."""
    observations = {}
    count = 0
    peak = 0.
    levels = []
    clipped = 0
    samples = 0
    for iq in bursts:
        count += 1
        levels.append(float(np.std(iq)))
        clipped += int(np.count_nonzero((abs(iq.real) >= 127) | (abs(iq.imag) >= 127)))
        samples += len(iq)
        diag = {}
        hits = detector(iq, rate, offsets_hz=offsets, diagnostics=diag)
        peak = max(peak, diag["best_pss"])
        seen = set()
        for hit in hits:
            carrier = round(center * 1_000_000) + int(hit["offset_hz"])
            key = (carrier, hit["pci"], hit["layout"], hit["cp"], hit["inverted"])
            if key in seen:
                continue
            seen.add(key)
            bucket = observations.setdefault(key, [])
            bucket.append(hit)
            if progress and len(bucket) == 2:
                print(f"  {carrier/1e6:.3f} MHz  PCI {hit['pci']}  {hit['layout']}  "
                      "matched in two bursts", file=sys.stderr, flush=True)
    if not count:
        raise ValueError("No complete IQ bursts")
    found = []
    for (hz, pci, layout, cp, inverted), hits in sorted(observations.items()):
        found.append(dict(mhz=hz / 1e6, pci=pci, layout=layout, cp=cp,
                          inverted=inverted, hits=len(hits), repeated=len(hits) >= 2,
                          cfo_hz=round(median(h["cfo_hz"] for h in hits)),
                          pss=round(max(h["pss"] for h in hits), 3),
                          sss=round(max(h["sss"] for h in hits), 3)))
    return dict(center_mhz=center, rate=rate, bursts=count, rms=round(median(levels), 2),
                clipped_pct=round(100 * clipped / samples, 2), best_pss=round(peak, 3),
                cells=found)


def measure(rx, center, offsets, rate, count, detector):
    rx.tune(center)
    before = rx.retries
    with closing(live_bursts(rx, rate, count)) as frames:
        result = analyze(frames, center, offsets, rate, progress=True, detector=detector)
    result["retries"] = rx.retries - before
    return result


def recheck(rx, stats, detector, count=96):
    """Recenter repeated carriers and change the sampling rate to reject aliases."""
    for mhz in sorted({c["mhz"] for c in stats["cells"] if c["repeated"]}):
        center, offsets = next(plan(None, mhz, 0))
        print(f"Checking {mhz:.3f} MHz at 40 MS/s", file=sys.stderr, flush=True)
        check = measure(rx, center, offsets, CHECK_RATE, count, detector)
        stats["retries"] += check["retries"]
        for cell in stats["cells"]:
            if cell["mhz"] == mhz and cell["repeated"]:
                cell["check_bursts"] = check["bursts"]
                cell["check_hits"] = sum(
                    other["hits"] for other in check["cells"]
                    if all(other[k] == cell[k] for k in ("mhz", "pci", "layout", "cp", "inverted"))
                )


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--port", help="ESP-SDR UART, e.g. /dev/cu.usbserial-XXXX")
    source.add_argument("--input", type=Path, help="offline signed 8-bit I,Q pairs")
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--mhz", type=float, help="carrier, SSB, or center of an IQ file in MHz")
    target.add_argument("--band", type=int, choices=sorted(BANDS), help="sweep a live downlink band")
    parser.add_argument("--nr", action="store_true", help="5G NR synchronization (default LTE)")
    parser.add_argument("--scs", type=int, choices=[15, 30], help="NR subcarrier spacing in kHz (default 15)")
    parser.add_argument("--span", type=float, default=0, help="total LTE search width in MHz (0 to 10)")
    parser.add_argument("--rate", type=int, default=RATE, help="sample rate in Hz (live 16000000 or 40000000)")
    parser.add_argument("--bursts", type=int, help="live bursts per tune (LTE 24, NR or 40 MS/s 96)")
    parser.add_argument("--gain", type=int, help="manual receiver gain index (default AGC)")
    parser.add_argument("--verify", action="store_true",
                        help="recheck repeated live matches at 40 MS/s")
    parser.add_argument("--verify-bursts", type=int, help="bursts per recheck (LTE 96, NR 480)")
    parser.add_argument("--baud", type=int, choices=[1_000_000, 2_000_000], default=2_000_000)
    parser.add_argument("--json", action="store_true", help="one JSON record per tune")
    args = parser.parse_args(argv)
    if args.port is not None and not args.port.strip():
        parser.error("Provide the receiver's serial port")
    if args.input and args.band:
        parser.error("Use --mhz for a recording")
    if args.verify and (not args.port or args.rate != RATE):
        parser.error("--verify needs live 16 MS/s input")
    if args.verify_bursts is not None and (not args.verify or args.verify_bursts < 2):
        parser.error("--verify-bursts requires --verify and a count of at least two")
    if args.verify_bursts is None:
        args.verify_bursts = 480 if args.nr else 96
    if args.input and (args.bursts is not None or args.gain is not None):
        parser.error("--gain and --bursts only apply to live input")
    if args.port and args.rate not in (RATE, CHECK_RATE):
        parser.error("Live capture uses 16 or 40 MS/s")
    if args.port and args.mhz is not None and not 1850 <= args.mhz <= 2850:
        parser.error("Select a carrier within ESP-SDR's measured 1850–2850 MHz range")
    if args.mhz is not None and (not math.isfinite(args.mhz) or not 0 < args.mhz < 10000):
        parser.error("Invalid center frequency")
    if (not 0 <= args.span <= 10 or not math.isclose(args.span * 5, round(args.span * 5))
            or ((args.band or args.nr) and args.span)):
        parser.error("Use --span 0..10 in steps of 0.2 MHz with LTE --mhz only")
    if args.scs and (not args.nr or (args.band and args.scs != 15)):
        parser.error("30 kHz spacing requires --nr --mhz")
    scs = args.scs or 15
    if args.bursts is None:
        args.bursts = 96 if args.nr or args.rate == CHECK_RATE else 24
    minimum = 2_880_000 * (scs // 15) if args.nr else 1_920_000
    if args.bursts < 1 or not minimum <= args.rate <= 80_000_000 or args.rate % 5000:
        parser.error(f"Use positive bursts and a sample rate of {minimum}–80000000 Hz in steps of 5000")
    if args.span * 500_000 + 530_000 > args.rate / 2:
        parser.error("Span leaves insufficient bandwidth for the sync signals")

    mode = "live" if args.port else "replay"
    radio = "NR" if args.nr else "LTE"
    detector, points = detect, None
    if args.nr:
        if __package__:
            from . import nr
        else:
            import nr
        detector = partial(nr.detect, scs_khz=scs)
        if args.band:
            points = nr.band_points(args.band)
    total = verified = 0
    context = connect(args.port, args.baud, args.gain) if args.port else nullcontext()
    with context as rx:
        for center, offsets in plan(args.band, args.mhz, args.span, rx is None, points):
            if rx is not None:
                print(f"{radio} at {center} MHz, {args.bursts} bursts", file=sys.stderr, flush=True)
                stats = measure(rx, center, offsets, args.rate, args.bursts, detector)
                if args.verify:
                    recheck(rx, stats, detector, args.verify_bursts)
                    verified += sum(c.get("check_hits", 0) >= 2 for c in stats["cells"])
            else:
                with args.input.open("rb") as stream:
                    stats = analyze(recording(stream, args.rate), center, offsets, args.rate,
                                    detector=detector)
            stats.update(mode=mode, radio=radio)
            if args.nr:
                stats["scs_khz"] = scs
            total += sum(cell["repeated"] for cell in stats["cells"])
            if args.json:
                print(json.dumps(stats), flush=True)
                continue
            print(f"{mode}  {stats['center_mhz']:g} MHz  {stats['bursts']} bursts  "
                  f"RMS {stats['rms']} counts  clipped {stats['clipped_pct']}%  "
                  f"best PSS {stats['best_pss']}  retries {stats.get('retries', 0)}", flush=True)
            for cell in stats["cells"]:
                label = "repeated" if cell["repeated"] else "single candidate"
                if "check_hits" in cell:
                    label += f", {cell['check_hits']}/{cell['check_bursts']} hits at 40 MS/s"
                    if cell["check_hits"] < 2:
                        label += " (inconclusive)"
                print(f"  {cell['mhz']:.3f} MHz  PCI {cell['pci']}  {cell['layout']}  "
                      f"{cell['hits']} hits  CFO {cell['cfo_hz']:+d} Hz  {label}", flush=True)
    if not args.json:
        print(f"{total} repeated {radio} cell matches ({mode})")
        if args.verify:
            print(f"{verified} repeated at both 16 and 40 MS/s")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit("Scan stopped.")
    except (OSError, ValueError, ImportError) as error:
        sys.exit(f"Scan stopped: {error}")
