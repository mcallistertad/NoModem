# SPDX-License-Identifier: AGPL-3.0-or-later
"""ESPARGOS ESP-SDR protocol 6, original ESP32 UART burst receiver."""
import json
import re
import secrets
import time
import zlib
from contextlib import contextmanager, suppress

import numpy as np


RATE = 16_000_000
CHECK_RATE = 40_000_000
RATE_CODE = {RATE: 6, CHECK_RATE: 1}
SAMPLES = 16380


class ProtocolError(OSError):
    pass


class Receiver:
    def __init__(self, port):
        self.port = port
        self.retries = 0
        self.gain = None
        self.mhz = None

    def sync(self, timeout=4.0):
        # UART bridges may reset the board when the port opens. Ignore boot
        # logs and any tail of an interrupted binary payload up to our nonce.
        deadline = time.monotonic() + timeout
        self.port.reset_input_buffer()
        while time.monotonic() < deadline:
            token = ("SYNC %d\n" % secrets.randbits(48)).encode()
            self.port.write(b"\n" + token)
            if self.port.read_until(token, size=4096).endswith(token):
                return
        raise ProtocolError("No ESP-SDR SYNC reply. Check port, firmware and UART speed.")

    def command(self, cmd, expected=None):
        self.port.write((cmd + "\n").encode("ascii"))
        raw = self.port.read_until(b"\n", size=512)
        if not raw.endswith(b"\n"):
            raise ProtocolError(f"Incomplete reply to {cmd}")
        line = raw.decode("ascii", "replace").strip()
        if line.startswith("ERR") or (expected is not None and line != expected):
            raise ProtocolError(f"{cmd}: unexpected reply {line[:100]!r}")
        return line

    def configure(self, gain=None):
        self.command("INFO", f"ESP32SDR 6 burst {SAMPLES}")
        caps = set(self.command("CAPS").split())
        if not {"IQ8", "CAPPHASE", "RX16", "RXLIMITS"} <= caps:
            raise ProtocolError("Receiver lacks 16 MS/s IQ8 capture or phase control")
        try:
            limits = json.loads(self.command("LIMITS?").removeprefix("LIMITS "))
            low, high, _ = limits["gain"]
            compatible = RATE_CODE.keys() <= set(limits["rates"]) and 8 in limits["bits"]
        except (ValueError, KeyError, TypeError) as error:
            raise ProtocolError("Invalid receiver limits") from error
        if not compatible:
            raise ProtocolError("16 and 40 MS/s IQ8 required")
        if gain is not None and not low <= gain <= high:
            raise ValueError(f"Gain outside receiver limits {low}–{high}")
        self.command("GAIN HARDWARE" if gain is None else f"GAIN MANUAL {gain}", "OK")
        self.command("BANDWIDTH 12", "OK")
        self.command("CAPPHASE RANDOM", "OK")
        self.gain = gain

    def tune(self, mhz):
        self.command(f"FREQ {mhz}", "OK")
        self.mhz = mhz

    def capture(self, rate=RATE):
        # CAP16 means 8 bits per component. Read one frame per request so a
        # missing byte can never spill into a later frame's samples.
        for attempt in range(3):
            try:
                line = self.command(f"CAP16 {SAMPLES} {RATE_CODE[rate]}")
                header = re.fullmatch(rf"DATA {SAMPLES} ([0-9a-fA-F]{{8}}) (\d+)", line)
                if not header:
                    raise ProtocolError("Invalid CAP16 header")
                payload = self.port.read(SAMPLES * 2)
                if len(payload) != SAMPLES * 2:
                    raise ProtocolError(f"Short IQ burst ({len(payload)} bytes)")
                if zlib.crc32(payload) != int(header[1], 16):
                    raise ProtocolError("IQ CRC mismatch")
                # Wire convention is I, -Q. Convert before negating -128.
                pair = np.frombuffer(payload, dtype=np.int8).astype(np.float32)
                return pair.view(np.complex64).conj()
            except ProtocolError:
                if attempt == 2:
                    raise
                self.retries += 1
                self.sync()
                # A board reset can also lose the LO and capture settings.
                # Never credit a retry to the old carrier until retuned.
                if self.mhz is not None:
                    self.configure(self.gain)
                    self.tune(self.mhz)


@contextmanager
def connect(path, baud=2_000_000, gain=None):
    import serial

    with serial.Serial(port=None, baudrate=2_000_000, timeout=0.55,
                       write_timeout=1, exclusive=True) as port:
        port.port = path
        port.dtr = port.rts = False
        port.open()
        rx = Receiver(port)
        try:
            rx.sync()
        except ProtocolError:
            # An earlier interrupted session can leave the bridge at 1 Mbaud.
            port.baudrate = 1_000_000
            rx.sync(timeout=2)
        try:
            if baud != port.baudrate:
                rx.command(f"BAUD {baud}", f"OK BAUD {baud}")
                port.baudrate = baud
                rx.sync()
            port.timeout = 1.2
            rx.configure(gain)
            yield rx
        finally:
            with suppress(OSError):
                rx.command("RELEASE", "OK")
