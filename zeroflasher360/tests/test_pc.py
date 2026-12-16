# SPDX-License-Identifier: GPL-2.0-only
import argparse
from contextlib import redirect_stdout
import hashlib
import importlib.util
import io
import json
import sys
from unittest import mock
from pathlib import Path
import struct
import tempfile
import unittest

spec = importlib.util.spec_from_file_location("zeroflasher360", Path(__file__).parents[1] / "tools/zeroflasher360.py")
zf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(zf)


class Port:
    in_waiting = 0  # Scripted replies become available on the corresponding read.

    def __init__(self, reply=b""):
        self.reply = bytearray(reply)
        self.sent = bytearray()

    def read(self, count):
        count = min(count, 17, len(self.reply))
        data = self.reply[:count]
        del self.reply[:count]
        return data

    def write(self, data):
        count = min(len(data), 7)
        self.sent.extend(data[:count])
        return count


class Capture:
    def __init__(self, disagree=False):
        self.pass_number = 0
        self.disagree = disagree

    def pages(self, start, count, sector, stream=False):
        self.pass_number += 1
        for page in range(start, start + count):
            value = page + (self.disagree and self.pass_number == 2)
            yield bytes([value]) * sector


class BenchmarkTests(unittest.TestCase):
    def test_modes_command_shapes_and_short_tail(self):
        class RecordingPort(Port):
            def read(self, n):
                requests.append(n)
                data = self.reply[:n]
                del self.reply[:n]
                return data

        for sector, command in ((528, 4), (512, 0x56)):
            image = [bytes([i]) * sector for i in range(65)]
            frames = b"".join(bytes(4) + data for data in image)
            for mode in ("jrunner", "split", "bulk"):
                requests = []
                port = RecordingPort(frames)
                sink = io.BytesIO() if mode == "jrunner" else None
                result, actual = zf.time_read(zf.ZeroFlasherClient(port), sector, 65, mode, 64, 0, sink)
                self.assertEqual(port.sent, struct.pack("<BI", command, 65))
                self.assertFalse(port.reply)
                stride = sector + 4
                self.assertEqual(requests, [stride * 64, stride] if mode == "bulk" else [4, sector] * 65)
                self.assertEqual(result["requests"], len(requests))
                self.assertEqual(result["serial_reads"], len(requests))
                self.assertEqual(actual, hashlib.sha256(b"".join(image)).digest())
                if sink:
                    self.assertEqual(sink.getvalue(), b"".join(image))

    def test_fragmented_bulk_and_rejected_pages(self):
        frames = bytes(4) + b"A" * 528
        for mode in ("bulk", "split"):
            for suffix, error in ((struct.pack("<I", 0x80000000), OSError), (bytes(7), TimeoutError)):
                client = zf.ZeroFlasherClient(Port(frames + suffix))
                with self.assertRaisesRegex(error, "0x80000000" if len(suffix) == 4 else "truncated"):
                    zf.time_read(client, 528, 2, mode, 64, 0)
        client = zf.ZeroFlasherClient(Port(frames * 3))
        result, _ = zf.time_read(client, 528, 3, "bulk", 2, 0)
        self.assertGreater(result["serial_reads"], result["requests"])

    def test_report_and_reference(self):
        with tempfile.TemporaryDirectory() as directory, redirect_stdout(io.StringIO()):
            root = Path(directory)
            ref, report = root / "original.bin", root / "report.json"
            ref.write_bytes(b"A" * 528)
            parser = argparse.ArgumentParser()
            zf.benchmark_options(parser)
            args = parser.parse_args(["--mode", "all", "--reference", str(ref), "--repeat", "2",
                                      "--report", str(report), "--disk-dir", directory])
            args.timeout = 5
            frame = bytes(4) + ref.read_bytes()
            port = Port(frame * 6)
            result = zf.benchmark(zf.ZeroFlasherClient(port), 528, args)
            self.assertEqual(port.sent, struct.pack("<BI", 4, 1) * 6)
            self.assertEqual(json.loads(report.read_text()), result)
            self.assertEqual(result["verification"], "reference matched")
            self.assertEqual(set(result["median_seconds"]), {"bulk", "split", "jrunner"})
            self.assertEqual(set(root.iterdir()), {ref, report})
            report.unlink()
            with self.assertRaisesRegex(OSError, "SHA-256 mismatch"):
                zf.benchmark(zf.ZeroFlasherClient(Port(bytes(532))), 528, args)
            self.assertFalse(report.exists())
            self.assertEqual(ref.read_bytes(), b"A" * 528)

    def test_cli_disconnect_preserves_first_error(self):
        class Disconnected(OSError):
            pass

        class Device(Port):
            is_open = True
            def __enter__(self): return self
            def __exit__(self, *args): self.close()
            def reset_input_buffer(self): pass
            def close(self): self.is_open = False
            def read(self, count):
                if not self.reply:
                    raise Disconnected("lost port")
                return super().read(count)

        device = Device(struct.pack("<II", 5, 0x23010))
        serial = mock.Mock(SerialException=Disconnected)
        serial.Serial.return_value = device
        with mock.patch.dict(sys.modules, serial=serial), mock.patch.object(zf.time, "sleep"), \
             mock.patch.object(sys, "argv", ["zf", "--port", "COM5", "bench-read"]), \
             redirect_stdout(io.StringIO()), self.assertRaisesRegex(SystemExit, "lost port"):
            zf.main()
        self.assertFalse(device.is_open)
        serial.Serial.assert_called_once_with("COM5", 115200, timeout=5, write_timeout=5)
        self.assertEqual(device.sent, b"".join(struct.pack("<BI", c, 0) for c in (0, 32, 33, 1))
                         + struct.pack("<BI", 4, 32768))


class ClientTests(unittest.TestCase):
    def test_fragmented_io(self):
        port = Port(b"abc" * 30)
        client = zf.ZeroFlasherClient(port)
        self.assertEqual(client.read_exact(90), b"abc" * 30)
        with self.assertRaises(TimeoutError):
            client.read_exact(1)
        client.send(3, 0x12345678, b"xyz" * 30)
        self.assertEqual(port.sent, bytes.fromhex("0378563412") + b"xyz" * 30)
        with self.assertRaises(OSError):
            zf.ZeroFlasherClient(Port(bytes.fromhex("00800000"))).status()

    def test_verified_publication_and_no_overwrite(self):
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / "stock.nand"
            digest = zf.publish_read(Capture(), target, 1, 2, 528)
            self.assertEqual(len(digest), 64)
            self.assertEqual(target.read_bytes(), b"\x01" * 528 + b"\x02" * 528)
            self.assertFalse(Path(str(target) + ".part").exists())
            with self.assertRaises(FileExistsError):
                zf.publish_read(Capture(), target, 1, 2, 528)
            target = Path(directory) / "bad.nand"
            with self.assertRaises(OSError):
                zf.publish_read(Capture(disagree=True), target, 1, 2, 528)
            self.assertFalse(target.exists())
            self.assertTrue(Path(str(target) + ".part").exists())

    def test_program_and_independent_compare(self):
        image = bytes(range(256)) * 4
        for stream in (False, True):
            reply = (b"\0" * 4 if stream else b"\0" * 8)
            reply += b"\0" * 4 + image[:512] + b"\0" * 4 + image[512:]
            port = Port(reply)
            with tempfile.TemporaryFile() as source:
                source.write(image); source.flush(); source.seek(0)
                zf.ZeroFlasherClient(port).program(source, 0, 512, stream)
            expected = (struct.pack("<BI", 0x58, 2) + image + b"\0") if stream else (
                struct.pack("<BI", 0x57, 0) + image[:512] + struct.pack("<BI", 0x57, 1) + image[512:])
            expected += struct.pack("<BI", 0x56, 2) if stream else (
                struct.pack("<BI", 0x55, 0) + struct.pack("<BI", 0x55, 1))
            self.assertEqual(port.sent, expected)
            self.assertFalse(port.reply)

    def test_stream_batch_tail_and_final_mismatch(self):
        class BatchPort(Port):
            def write(self, data):
                writes.append(len(data))
                self.sent.extend(data)
                return len(data)

        for sector, command, read in ((528, 6, 4), (512, 0x58, 0x56)):
            pages = [bytes([i]) * sector for i in range(17)]
            image = b"".join(pages)
            reply = b"\0" * 4 + b"".join(b"\0" * 4 + p for p in pages)
            for mismatch in (False, True):
                writes = []
                port = BatchPort(reply)
                client = zf.ZeroFlasherClient(port)
                with tempfile.TemporaryFile() as source:
                    source.write(image)
                    source.seek(0)
                    if mismatch:
                        port.reply[-1] ^= 1
                        with self.assertRaisesRegex(OSError, "comparison failed"):
                            client.program(source, 0, sector, True)
                    else:
                        client.program(source, 0, sector, True)
                self.assertFalse(client.incomplete)
                self.assertEqual(writes, [5, 16 * sector, sector, 1, 5])
                self.assertEqual(port.sent, struct.pack("<BI", command, 17) + image + b"\0" +
                                 struct.pack("<BI", read, 17))

    def test_stream_early_status_stops_payload(self):
        class RefusingPort(Port):
            @property
            def in_waiting(self):
                return len(self.reply) if len(self.sent) > 5 else 0

        for status in (0x80000000, 0):
            port = RefusingPort(struct.pack("<I", status))
            client = zf.ZeroFlasherClient(port)
            with tempfile.TemporaryFile() as source:
                source.write(b"x" * (17 * 528))
                source.seek(0)
                with self.assertRaises(OSError):
                    client.program(source, 0, 528, True)
            self.assertTrue(client.incomplete)
            self.assertEqual(len(port.sent), 5 + 16 * 528)

    def test_refuse_invalid_image_or_stream_range(self):
        client = zf.ZeroFlasherClient(Port())
        with tempfile.TemporaryFile() as source:
            source.write(b"x"); source.flush(); source.seek(0)
            with self.assertRaises(ValueError):
                client.program(source, 0, 528)
            with self.assertRaises(ValueError):
                list(client.pages(1, 1, 512, True))
        self.assertEqual(client.port.sent, b"")


if __name__ == "__main__":
    unittest.main()
