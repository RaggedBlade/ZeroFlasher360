#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""PicoFlasher v5 client for ZeroFlasher360's single command port (requires pyserial)."""
import argparse
from contextlib import nullcontext
import hashlib
import json
import math
import os
import platform
import statistics
import tempfile
from pathlib import Path
import struct
import time


class ZeroFlasherClient:
    def __init__(self, port):
        self.port = port
        self.read_calls = 0
        self.incomplete = False

    def read_chunk(self, size):
        self.read_calls += 1
        chunk = self.port.read(size)
        if not chunk:
            raise TimeoutError("Command timed out or was truncated; keep the SD undo journals")
        return chunk

    def read_exact(self, size):
        result = bytearray()
        while len(result) < size:
            result.extend(self.read_chunk(size - len(result)))
        return bytes(result)

    def write_all(self, data):
        view = memoryview(data)
        while view:
            sent = self.port.write(view)
            if not sent:
                raise TimeoutError("USB write stopped; keep the SD undo journals")
            view = view[sent:]

    def send(self, command, argument=0, payload=b""):
        packet = struct.pack("<BI", command, argument) + payload
        self.incomplete = True
        self.write_all(packet)
        self.incomplete = command in (0x06, 0x58)

    def word(self):
        return struct.unpack("<I", self.read_exact(4))[0]

    def status(self):
        value = self.word()
        if value:
            raise OSError(f"The flash controller refused the operation: 0x{value:08x}")

    def flash_config(self):
        self.send(0x21)
        self.send(0x01)
        config = self.word()
        if config in (0, 0xffffffff):
            raise OSError("Console not identified; check standby power and SPI wiring")
        return config

    def identify(self):
        config = self.flash_config()
        emmc = config >> 28 == 0xc
        if emmc:
            self.send(0x51)
            self.status()
        return config, 512 if emmc else 528

    def pages(self, start, count, sector, stream=False):
        if stream and start:
            raise ValueError("PicoFlasher streams start at page zero; omit --stream for a range")
        if stream:
            self.send(0x56 if sector == 512 else 0x04, count)
        for page in range(start, start + count):
            if not stream:
                self.send(0x55 if sector == 512 else 0x02, page)
            self.status()
            yield self.read_exact(sector)

    def program(self, source, start, sector, stream=False):
        size = os.fstat(source.fileno()).st_size
        if not size or size % sector:
            raise ValueError(f"Image size must be a nonzero multiple of {sector} bytes")
        count = size // sector
        self._program_pages(source, start, count, sector, stream)
        # Independent final pass, in addition to ZeroFlasher360's per-page read-back.
        source.seek(0)
        for data in self.pages(start, count, sector, stream):
            if source.read(sector) != data:
                raise OSError("Final console comparison failed; keep all undo journals")

    def _program_pages(self, source, start, count, sector, stream):
        # The device benchmark times this phase separately from its full readback.
        if stream and start:
            raise ValueError("PicoFlasher streams start at page zero")
        if stream:
            self.send(0x58 if sector == 512 else 0x06, count)
        # Pico's 16-page batches align both media to complete 64-byte USB packets.
        batch = 16 if stream else 1
        for offset in range(0, count, batch):
            size = min(batch, count - offset) * sector
            data = source.read(size)
            if len(data) != size:
                raise OSError("Source image changed during programming")
            if stream:
                if self.port.in_waiting:
                    self.status()
                    raise OSError("Unexpected success before the stream trailer")
                self.write_all(data)
            else:
                self.send(0x57 if sector == 512 else 0x03, start + offset, data)
                self.status()
        if stream:
            self.write_all(b"\0")
            self.incomplete = False
            self.status()


def publish_read(client, target, start, count, sector, stream=False):
    target = Path(target)
    partial = target.with_name(target.name + ".part")
    if target.exists():
        raise FileExistsError(target)
    digest = hashlib.sha256()
    # Exclusive creation keeps originals intact, including failed earlier captures.
    with partial.open("x+b") as saved:
        for data in client.pages(start, count, sector, stream):
            saved.write(data)
            digest.update(data)
        saved.flush()
        os.fsync(saved.fileno())
        saved.seek(0)
        for data in client.pages(start, count, sector, stream):
            if saved.read(sector) != data:
                raise OSError("Two console passes differ; only the .part file was retained")
        saved.seek(0)
        actual = hashlib.sha256()
        for chunk in iter(lambda: saved.read(65536), b""):
            actual.update(chunk)
        if actual.digest() != digest.digest():
            raise OSError("Saved image verification failed")
    # Atomic no-replace publication; failure retains .part and never replaces a target.
    os.link(partial, target)
    partial.unlink()
    return digest.hexdigest()


def number(text):
    value = int(text, 0)
    if not 0 <= value <= 0xffffffff:
        raise argparse.ArgumentTypeError("Expected an unsigned 32-bit integer")
    return value


def benchmark_options(parser):
    parser.add_argument("--mode", choices=("jrunner", "split", "bulk", "all"), default="jrunner",
                        help="jrunner: separate status/data + temporary file (default), "
                             "split: same reads in memory, bulk: grouped frames, all: compare all three")
    parser.add_argument("--pages", type=number, help="Page count from zero (default: reference size, "
                        "otherwise 32768 NAND or 98304 eMMC)")
    parser.add_argument("--batch-pages", type=number, default=64, help="Frames per bulk read (1-1024)")
    parser.add_argument("--repeat", type=number, default=1, help="Passes per mode (default: 1)")
    parser.add_argument("--progress-every", type=number, default=0,
                        help="Show progress every N pages, 32 for J-Runner NAND cadence (default: off)")
    parser.add_argument("--disk-dir", type=Path, default=Path.cwd(),
                        help="Temporary file location for jrunner mode (default: current directory)")
    parser.add_argument("--reference", type=Path, help="Compare every pass to this local raw image")
    parser.add_argument("--label", default="", help="Run identifier, e.g. laptop-cable-A")
    parser.add_argument("--report", type=Path, help="Save timings as a new JSON file")


def bulk_pages(client, count, sector, batch):
    client.send(0x56 if sector == 512 else 0x04, count)
    stride = sector + 4
    for first in range(0, count, batch):
        size = min(batch, count - first) * stride
        frames = bytearray()
        for offset in range(0, size, stride):
            # A failed page ends the stream after just the status word.
            while len(frames) < offset + 4:
                frames.extend(client.read_chunk(size - len(frames)))
            status, = struct.unpack_from("<I", frames, offset)
            if status:
                raise OSError(f"Page {first + offset // stride} failed with 0x{status:08x}")
            while len(frames) < offset + stride:
                frames.extend(client.read_chunk(size - len(frames)))
            yield frames[offset + 4:offset + stride]


def file_hash(source):
    digest = hashlib.sha256()
    for chunk in iter(lambda: source.read(65536), b""):
        digest.update(chunk)
    return digest.digest()


def time_read(client, sector, count, mode, batch, progress_every, output=None):
    """One stream. Return measurements and payload digest without publishing a backup."""
    digest = hashlib.sha256()
    bulk = mode == "bulk"
    stream = (bulk_pages(client, count, sector, batch) if bulk
              else client.pages(0, count, sector, stream=True))
    before = client.read_calls
    started = time.perf_counter()
    for page, data in enumerate(stream):
        if output is not None and output.write(data) != sector:
            raise OSError("Short benchmark file write")
        digest.update(data)
        if progress_every and page % progress_every == 0:
            print(f"\r{mode}  {page // progress_every:X}  {page * 100 // count}%", end="", flush=True)
    if output is not None:
        output.flush()
    elapsed = time.perf_counter() - started
    if progress_every:
        print(f"\r{mode}  100%           ")
    if output is not None:
        output.seek(0)
        if file_hash(output) != digest.digest():
            raise OSError("Temporary file verification failed")
    return {
        "mode": mode, "seconds": elapsed, "kib_per_second": count * sector / 1024 / elapsed,
        "requests": (count + batch - 1) // batch if bulk else count * 2,
        "serial_reads": client.read_calls - before,
    }, digest.digest()


def benchmark(client, sector, args):
    expected = None
    count = args.pages
    if args.reference:
        with args.reference.open("rb") as source:
            size = os.fstat(source.fileno()).st_size
            if count is None:
                count = size // sector
            if not 0 < count <= 0xffffffff or count * sector != size:
                raise ValueError(f"Reference must match the requested number of {sector}-byte pages")
            expected = file_hash(source)
    if count is None:
        count = 98304 if sector == 512 else 32768
    modes = ("bulk", "split", "jrunner") if args.mode == "all" else (args.mode,)
    results = []
    print(f"{count} pages x {sector} bytes, {args.timeout:g}s timeout, {args.repeat} pass(es) per mode")
    for index in range(args.repeat):
        # Rotate the first mode to spread cache and warm-up effects across runs.
        shift = index % len(modes)
        for mode in modes[shift:] + modes[:shift]:
            sink = (tempfile.TemporaryFile(dir=args.disk_dir, buffering=4096)
                    if mode == "jrunner" else nullcontext())
            with sink as output:
                result, digest = time_read(client, sector, count, mode, args.batch_pages,
                                           args.progress_every, output)
            if expected is not None and digest != expected:
                raise OSError(f"{mode} pass {index + 1}: SHA-256 mismatch")
            expected = digest
            result["pass"] = index + 1
            results.append(result)
            print(f"{mode:7} {index + 1}: {result['seconds']:.2f} s, "
                  f"{result['kib_per_second']:.1f} KiB/s, {result['serial_reads']} serial reads")
    medians = {m: statistics.median(r["seconds"] for r in results if r["mode"] == m) for m in modes}
    if args.repeat > 1:
        print("Median seconds:", ", ".join(f"{m} {t:.2f}" for m, t in medians.items()))
    verification = "reference matched" if args.reference else (
        "all passes matched" if len(results) > 1 else "single pass, no reference")
    print("SHA-256:", verification)
    report = dict(label=args.label, system=platform.system(), python=platform.python_version(),
                  pages=count, sector_bytes=sector, timeout=args.timeout, batch_pages=args.batch_pages,
                  progress_every=args.progress_every, verification=verification,
                  runs=results, median_seconds=medians)
    if args.report:
        with args.report.open("x", encoding="utf-8") as saved:
            json.dump(report, saved, indent=2)
            saved.write("\n")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Command port, e.g. COM8 or /dev/cu.usbmodem...")
    parser.add_argument("--timeout", type=float, help="Seconds per reply (bench-read: 5, others: 180)")
    sub = parser.add_subparsers(dest="operation", required=True)
    sub.add_parser("identify")
    benchmark_options(sub.add_parser("bench-read", help="Time read-only streams without saving a backup"))
    for operation in ("read", "write", "compare"):
        p = sub.add_parser(operation)
        p.add_argument("image", type=Path)
        p.add_argument("--start", type=number, default=0, help="Page/sector index, not a byte offset")
        if operation == "read":
            p.add_argument("--pages", type=number, required=True)
        p.add_argument("--stream", action="store_true", help="v5 stream from page zero, including verification")
    p = sub.add_parser("erase")
    p.add_argument("--start", type=number, default=0)
    p.add_argument("--blocks", type=number, required=True)
    p = sub.add_parser("reg-read"); p.add_argument("register", type=number)
    p = sub.add_parser("reg-write"); p.add_argument("register", type=number); p.add_argument("value", type=number)
    p = sub.add_parser("smc"); p.add_argument("state", choices=("start", "stop", "debug-on", "debug-off"))
    p = sub.add_parser("clock"); p.add_argument("khz", type=number)
    p = sub.add_parser("smbus"); p.add_argument("address", type=number)
    p.add_argument("--tx", default="", help="Hex bytes for the write leg")
    p.add_argument("--rx", type=number, default=0)
    p = sub.add_parser("card-info"); p.add_argument("output", type=Path)
    args = parser.parse_args()
    if args.operation == "bench-read":
        if args.pages == 0 or not args.repeat or not 1 <= args.batch_pages <= 1024:
            parser.error("Use positive --pages and --repeat and a --batch-pages from 1 to 1024")
        if args.report and (args.report.exists() or not args.report.parent.is_dir()):
            parser.error("--report requires a new file in an existing directory")
        if args.mode in ("all", "jrunner") and not args.disk_dir.is_dir():
            parser.error("--disk-dir must be an existing directory")
        if args.reference and not args.reference.is_file():
            parser.error("--reference requires a local image file")
    if args.timeout is None:
        args.timeout = 5 if args.operation == "bench-read" else 180
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.operation == "read" and args.pages == 0:
        parser.error("--pages must be positive")
    if args.operation == "erase" and args.blocks == 0:
        parser.error("--blocks must be positive")
    import serial  # pyserial is only needed for an actual USB connection.
    with serial.Serial(args.port, 115200, timeout=args.timeout, write_timeout=args.timeout) as port:
        # Let the device discard an abandoned packet after the port's DTR transition.
        time.sleep(1.1)
        port.reset_input_buffer()
        client = ZeroFlasherClient(port)
        client.send(0)
        version = client.word()
        if version != 5:
            raise OSError(f"Expected PicoFlasher protocol 5, got {version}")
        client.send(0x20, 0)
        stopped = False
        try:
            op = args.operation
            if op == "smc":
                commands = {"start": (0x22, 0), "stop": (0x21, 0), "debug-on": (0x23, 1), "debug-off": (0x23, 0)}
                client.send(*commands[args.state])
                print("SMC command sent")
            elif op == "bench-read":
                stopped = True
                # SD eMMC images have no physical INIT. ZeroFlasher360 initializes
                # live eMMC itself when checking the stream range.
                config = client.flash_config()
                benchmark(client, 512 if config >> 28 == 0xc else 528, args)
            elif op == "clock":
                client.send(0x27, args.khz); print(f"Clock ceiling: {client.word()} Hz (throughput depends on transport/profile)")
            elif op == "smbus":
                data = bytes.fromhex(args.tx)
                if args.address > 0x7f or len(data) > 64 or args.rx > 64:
                    raise ValueError("SMBus requires a 7-bit address and at most 64 bytes per leg")
                client.send(0x26, args.address | len(data) << 8 | args.rx << 16, data)
                result = client.word()
                if result & 0x80000000 or result >> 16 != args.rx or result & 0xffff != len(data):
                    raise OSError(f"SMBus transfer failed: 0x{result:08x}")
                print(client.read_exact(args.rx).hex())
            else:
                stopped = True
                config, sector = client.identify()
                if op == "identify":
                    print(f"Protocol {version}, config {config:08x}, {sector} bytes/page")
                elif op == "read":
                    print(publish_read(client, args.image, args.start, args.pages, sector, args.stream))
                elif op in ("write", "compare"):
                    with args.image.open("rb") as source:
                        size = os.fstat(source.fileno()).st_size
                        if not size or size % sector:
                            raise ValueError(f"Image size must be a nonzero multiple of {sector}")
                        if op == "write":
                            client.program(source, args.start, sector, args.stream)
                        else:
                            for data in client.pages(args.start, size // sector, sector, args.stream):
                                if source.read(sector) != data:
                                    raise OSError("Console bytes differ")
                    print("Console bytes verified")
                elif op == "erase":
                    if sector == 512:
                        raise ValueError("Managed eMMC uses overwrite commands, not NAND block erase")
                    major, minor = (config >> 17) & 3, (config >> 4) & 3
                    block = 256 if major and minor == 2 else 512 if major and minor == 3 else 32
                    if args.start % block:
                        raise ValueError(f"--start must be aligned to {block} pages")
                    for i in range(args.blocks):
                        client.send(5, args.start + i * block); client.status()
                    print("Erase verified by ZeroFlasher360; retain the SD undo journals")
                elif op in ("reg-read", "reg-write"):
                    if args.register > 255:
                        raise ValueError("Register must fit in one byte")
                    if op == "reg-read":
                        client.send(0x24, args.register); print(f"{client.word():08x}")
                    else:
                        client.send(0x25, args.register, struct.pack("<I", args.value))
                        print("Register command sent; check ZeroFlasher360 for a refusal on exit")
                elif op == "card-info":
                    if sector != 512:
                        raise ValueError("Card registers require eMMC")
                    registers = bytearray()
                    for command, length in ((0x53, 16), (0x52, 16), (0x54, 512)):
                        client.send(command)
                        data = client.read_exact(length)
                        if not any(data):
                            raise OSError("Card register read failed")
                        registers.extend(data)
                    with args.output.open("xb") as saved:
                        saved.write(registers); saved.flush(); os.fsync(saved.fileno())
                    print("Saved CSD, CID, EXT_CSD (544 bytes)")
        except serial.SerialException as exc:
            if args.operation != "bench-read":
                raise
            # The device can return to CLI on a stream failure. A second write
            # to the vanished port would hide the actual receive error.
            port.close()
            raise SystemExit(f"Benchmark USB connection lost ({exc}). Check the Flipper screen.") from None
        finally:
            # Never append a command to a truncated page or stream. ZeroFlasher360 releases SMC on abort.
            if port.is_open:
                if stopped and not client.incomplete:
                    client.send(0x22)
                port.flush()


if __name__ == "__main__":
    main()
