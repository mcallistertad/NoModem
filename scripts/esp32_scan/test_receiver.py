# SPDX-License-Identifier: AGPL-3.0-or-later
"""Offline ESP-SDR UART frames, no serial driver or hardware required."""
from io import BytesIO
import unittest
from unittest.mock import Mock, call, patch
import zlib

if __package__:
    from . import receiver
else:
    import receiver


# A newline in the binary payload must not split a frame. The first Q
# component also checks that negating -128 does not overflow a signed byte.
PAYLOAD = b"\xff\x80\x0a\x7f" * 8190
HEADER = f"DATA 16380 {zlib.crc32(PAYLOAD):08x} 1024\n".encode()
CAPTURE = b"CAP16 16380 6\n"


class ReceiverTests(unittest.TestCase):
    def setUp(self):
        self.port = Mock()
        self.rx = receiver.Receiver(self.port)

    def test_binary_frame(self):
        stream = BytesIO(HEADER + PAYLOAD + HEADER + PAYLOAD)
        self.port.read_until.side_effect = lambda delimiter, size: stream.readline(size)
        self.port.read.side_effect = stream.read
        samples = self.rx.capture()
        self.port.write.assert_called_once_with(CAPTURE)
        self.port.read.assert_called_once_with(32760)
        self.assertEqual(len(samples), 16380)
        self.assertEqual(samples[:2].tolist(), [-1 + 128j, 10 - 127j])
        self.assertEqual(self.rx.capture()[-1], 10 - 127j)
        self.assertEqual(stream.read(), b"")

    @patch.object(receiver.secrets, "randbits", side_effect=[11, 12])
    def test_sync_ignores_stale_nonce_and_boot_log(self, _):
        self.port.read_until.side_effect = [b"SYNC 10\n", b"\xffboot\nSYNC 12\n"]
        self.rx.sync()
        self.port.reset_input_buffer.assert_called_once_with()
        self.assertEqual(self.port.write.call_args_list,
                         [call(b"\nSYNC 11\n"), call(b"\nSYNC 12\n")])

    @patch.object(receiver.secrets, "randbits", side_effect=[21, 22])
    def test_discard_bad_crc_and_short_frame_before_recovering(self, _):
        self.port.read_until.side_effect = [HEADER, b"SYNC 21\n", HEADER, b"SYNC 22\n", HEADER]
        self.port.read.side_effect = [b"\x00" + PAYLOAD[1:], PAYLOAD[:-1], PAYLOAD]
        self.assertEqual(self.rx.capture()[0], -1 + 128j)
        self.assertEqual(self.rx.retries, 2)
        self.assertEqual(self.port.write.call_args_list, [
            call(CAPTURE), call(b"\nSYNC 21\n"), call(CAPTURE), call(b"\nSYNC 22\n"), call(CAPTURE)
        ])

    def test_retries_are_bounded(self):
        for frame, error in ((PAYLOAD[:-1], "Short IQ burst"), (bytes(32760), "CRC mismatch")):
            with self.subTest(error=error), patch.object(self.rx, "sync") as sync:
                self.port.read_until.return_value = HEADER
                self.port.read.return_value = frame
                with self.assertRaisesRegex(receiver.ProtocolError, error):
                    self.rx.capture()
                self.assertEqual(sync.call_count, 2)

    @patch.object(receiver.secrets, "randbits", return_value=33)
    def test_retune_after_reboot(self, _):
        setup = [b"ESP32SDR 6 burst 16380\n", b"CAPS IQ8 CAPPHASE RX16 RXLIMITS\n",
                 b'LIMITS {"rates":[16000000,40000000],"bits":[8,10],"gain":[0,81,1]}\n',
                 b"OK\n", b"OK\n", b"OK\n", b"OK\n"]
        self.port.read_until.side_effect = setup + [b"", b"SYNC 33\n"] + setup + [HEADER]
        self.port.read.return_value = PAYLOAD
        self.rx.configure(32)
        self.rx.tune(2140)
        self.rx.capture(receiver.CHECK_RATE)
        self.assertEqual(self.port.write.call_args_list[-5:], [
            call(b"GAIN MANUAL 32\n"), call(b"BANDWIDTH 12\n"), call(b"CAPPHASE RANDOM\n"),
            call(b"FREQ 2140\n"), call(b"CAP16 16380 1\n")
        ])

    def test_wrong_firmware_or_truncated_info(self):
        for line in (b"S3SDR 6 burst 16380\n", b"ESP32SDR 5 burst 16380\n", b"ESP32SDR 6 burst 16380"):
            with self.subTest(line=line):
                port = Mock()
                port.read_until.return_value = line
                with self.assertRaises(receiver.ProtocolError):
                    receiver.Receiver(port).configure()
                port.write.assert_called_once_with(b"INFO\n")


if __name__ == "__main__":
    unittest.main()
