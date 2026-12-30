# Cell search with an original ESP32 and a Mac

Use an ESP32-WROOM-32D as a burst receiver. The Mac searches the samples for
LTE or 5G NR synchronization signals and reports physical cell IDs (PCIs).
No SIM or reader is involved. The board waits for commands between scans.

The [ESP-SDR receiver](https://github.com/ESPARGOS/esp-sdr/tree/1e8715f04a7776cadf5767db8613c9cd23200b75)
runs on the original ESP32. The host does the signal processing that uses
S3-specific instructions in the onboard scanner. This version stops at primary
and secondary synchronization (PSS and SSS). It does not decode MIB or SIB1,
identify operators, sign in, or exchange traffic. PCIs can repeat across carriers
and sites. Keep live scan logs private.

**Tested on an ESP32-WROOM-32D with a Mac.** Four LTE signals matched in
multiple bursts at both 16 and 40 MS/s. The NR detector found the expected
PCI in a [published 5G recording](https://destevez.net/2024/03/5g-nr-downlink-reference-signals/).
Live NR reception remains unverified.

**Lab setup.** The scanner sends only receiver commands. ESP-SDR warns that
[the chip's startup and background calibration can transmit](https://github.com/ESPARGOS/esp-sdr/blob/1e8715f04a7776cadf5767db8613c9cd23200b75/docs/rx-controls.md#receive-calibration).
Use a shielded or cabled lab with an authorized test cell and permission on the
frequencies involved. The offline checks below need no hardware.

## Get the scanner

The [scanner and tests](../scripts/esp32_scan) live on the fork's
`feature/esp32-classic` branch. For a fresh checkout, run

```sh
git clone --single-branch --branch feature/esp32-classic https://github.com/mcallistertad/NoModem.git NoModem-classic
cd NoModem-classic
```

## Run a scan

If the board already responds as `ESP32SDR 6 burst 16380`, leave its firmware
in place. For a new board, back up its existing flash before installing the
original **ESP32** UART burst profile from the [ESP-SDR installer](https://espargos.net/espsdr/app/flash.html).
The tested firmware revision is `1e8715f04a7776cadf5767db8613c9cd23200b75`.
Close other serial monitors. A CP2102N bridge works at 2 Mbaud on the tested Mac.

From the NoModem directory, use Python 3.9 or newer. The first two commands
prepare the environment once. Replace the example port with your board's path.

```sh
python3 -m venv .build/lte-venv
.build/lte-venv/bin/python -m pip install -r scripts/esp32_scan/requirements.txt
.build/lte-venv/bin/python -m serial.tools.list_ports -v
port=/dev/cu.usbserial-EXAMPLE
.build/lte-venv/bin/python scripts/esp32_scan/scan.py --port "$port" --band 1 --verify
```

| Goal | Arguments after the port |
|---|---|
| Search for LTE | `--band 1`, `--band 3` or `--band 7` |
| Check a specific LTE carrier | `--mhz 2140 --bursts 48` |
| Search 6 MHz around a center | `--mhz 2140 --span 6` |
| Check for sample-rate aliases | Add `--verify` to recheck repeated matches at 40 MS/s |
| Find 5G NR synchronization blocks | `--nr --band 1`, `--nr --band 3` or `--nr --band 7` |
| Check an NR synchronization block at a known frequency | `--nr --mhz 2112.15 --scs 15` (15 or 30 kHz) |
| Write one JSON record per tune to stdout | Add `--json` |

The sweeps cover 2110–2170 MHz, 1850–1880 MHz (upper Band 3 only) and
2620–2690 MHz. LTE steps by 100 kHz. NR checks the 15 kHz synchronization
raster in each band. For NR, the frequency refers to the synchronization
block. A successful tuning command alone cannot establish that the receiver
has locked. See ESP-SDR's [measurements](https://github.com/ESPARGOS/esp-sdr/blob/1e8715f04a7776cadf5767db8613c9cd23200b75/docs/rx-controls.md#measured-reception-range).

## Read the results

- **Single candidate** means one burst contained matching PSS and SSS. The
  scan counts a match as repeated only after another burst agrees on the
  frequency, PCI, frame layout, cyclic prefix and spectrum orientation.
- **Verification** retunes to each repeated carrier and takes 96 fresh LTE bursts
  or 480 NR bursts at 40 MS/s. Adjust this with `--verify-bursts`.
  Signals folded into the passband by sampling can move when the
  sample rate changes. Two hits at each rate provide stronger evidence. A weak
  signal can also be missed in the shorter verification bursts.
- **CFO** is the measured carrier frequency offset in Hz. RMS is the spread of
  the receiver samples in ADC counts. Neither RMS nor the normalized correlation
  scores are calibrated signal strength in dBm.
- There are gaps between bursts. At 16 MS/s each 16,380-sample burst covers
  about 1.024 ms, shorter than the 5 ms LTE synchronization interval. The
  scanner randomizes capture phase. Increase `--bursts` if a scan misses a cell.
  At 40 MS/s each burst covers about 0.41 ms. NR synchronization can be less frequent.
- For clipping, try a lower manual gain with `--gain` (a table index). For serial
  errors try `--baud 1000000`. The host checks frame length and CRC32 and retries
  up to twice. It never uses a partial burst. Live samples stay in memory.

## Offline checks

```sh
.build/lte-venv/bin/python -m unittest discover -s scripts/esp32_scan
.build/lte-venv/bin/python scripts/esp32_scan/scan.py --input example.iq8 --mhz 2140 --rate 16000000
```

The optional recording is a stream of signed 8-bit I,Q pairs at the specified
sample rate in Hz. Supply the recording's center in MHz. At 16 or 40 MS/s,
the host reads frames of exactly 16,380 pairs so separate snapshots stay
separate. At other rates it reads continuous data in windows of about 1.024 ms.
It ignores an incomplete final window.
The live [CAP16 protocol](https://github.com/ESPARGOS/esp-sdr/blob/1e8715f04a7776cadf5767db8613c9cd23200b75/docs/protocol.md#captures)
sends I,−Q. The host converts that format before detection. Replay expects
ordinary I,Q with no serial headers.
