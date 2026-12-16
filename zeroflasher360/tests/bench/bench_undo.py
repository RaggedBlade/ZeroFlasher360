#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Count actual production undo I/O and independently encode its journal format.

These are deterministic host operation counts, not physical elapsed-time results.
"""
import argparse
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

APP = Path(__file__).resolve().parents[2]
ROOT = APP.parent
COUNTS = (1, 2, 8, 32, 65, 129)
NUMERIC = "block_pages records journal_bytes save_reads save_read_bytes save_seeks recover_reads recover_read_bytes recover_seeks save_console recover_console recover_writes sd_writes syncs".split()


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def golden(media, pages, count):
    sector = 512 if media == "eMMC" else 528
    config = 0xc0462002 if media == "eMMC" else {32: 0x1198010, 256: 0x8a3020, 512: 0x8a3030}[pages]
    capacity = 0x18002 if media == "eMMC" else (32768 if pages == 32 else 524288)
    header = struct.pack("<6I", 0x494e494d, 0x31425355, config & ~8, sector, pages, capacity)
    result = bytearray(header)
    slots = {}
    for ordinal in range(count):
        page = (0, 1, 255, 256, 0x18000, capacity - 1)[ordinal % 6] if media == "eMMC" else 0
        data = slots.get(page, bytes((page + b) & 255 for b in range(sector))) if media == "eMMC" else b"".join(bytes((p+b) & 255 for b in range(sector)) for p in range(pages))
        record = struct.pack("<I", page) + data
        result.extend(record + hashlib.sha256(header + record).digest())
        if media == "eMMC":
            slots[page] = bytes((ordinal * 37 + b * 11 + (b >> 4)) & 255 for b in range(sector))
    return bytes(result)


def multiple_journal(records):
    """Independent model, including wraparound of the console fixture's slots."""
    header = struct.pack("<6I", 0x494e494d, 0x31425355, 0x1198010, 528, 32, 32768)
    slots = [bytes((slot+b) & 255 for b in range(528)) for slot in range(512)]
    image = bytearray(header)
    for ordinal in range(records):
        page = ordinal * 32
        saved = b"".join(slots[page+p] for p in range(32))
        record = struct.pack("<I", page) + saved
        image.extend(record + hashlib.sha256(header + record).digest())
        for p in range(32):
            slots[page+p] = bytes([255]) * 528
        slots[page] = bytes((ordinal*37 + b*11 + (b >> 4)) & 255 for b in range(528))
    return bytes(image)


def check(row):
    n, p = row["records"], row["block_pages"]
    # A new journal is always reread once to authenticate its 24-byte header.
    if row["media"] == "eMMC":
        expected = dict(journal_bytes=24 + 548*n, save_reads=3*n+2,
                        save_read_bytes=(548+32+256)*n+152, save_seeks=5*n+3,
                        recover_reads=6+5*n, recover_read_bytes=280+256+1288*n,
                        recover_seeks=6*n+6, save_console=3*n,
                        recover_console=n, recover_writes=n, sd_writes=3*n+3, syncs=3*n+3)
    else:
        assert n == 1 and p in (32, 256, 512)
        expected = dict(journal_bytes=60+528*p, save_reads=p//8+6,
                        save_read_bytes=476+528*p, save_seeks=8,
                        recover_reads=3*p//8+13, recover_read_bytes=800+1584*p,
                        recover_seeks=13, save_console=3*p+5, recover_console=2*p+12,
                        recover_writes=p, sd_writes=p//8+7, syncs=6)
    for key, value in expected.items():
        assert row[key] == value, (row, key, value)


def run(output, args):
    binary = output / "undo-test"
    flags = ["-O2", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    command = [os.environ.get("CC", "cc"), *flags,
               "-I"+str(APP/"tests/stubs"), "-I"+str(ROOT/"tests/storage_mocks"), "-I"+str(ROOT/"app"),
               str(APP/"tests/test_undo_io.c"),
               str(APP/"zf_host.c"),
               str(ROOT/"app/nand_sha256.c"), "-o", str(binary)]
    subprocess.run(command, check=True)
    execution = subprocess.run([str(binary), str(output)], text=True, capture_output=True)
    if execution.returncode:
        raise RuntimeError(execution.stderr[-3000:] + execution.stdout[-3000:])
    lines = [line[5:] for line in execution.stdout.splitlines() if line.startswith("UNDO,")]
    rows = list(csv.DictReader(io.StringIO("\n".join(lines))))
    assert len(rows) == 9
    keys = set()
    for row in rows:
        for key in NUMERIC:
            row[key] = int(row[key])
        key = (row["media"], row["block_pages"], row["records"])
        assert key not in keys
        keys.add(key)
        check(row)
        image = output/row["journal_file"]
        assert image.read_bytes() == golden(*key), (key, "journal bytes differ from independent oracle")
        row["journal_sha256"] = sha(image)
    assert keys == {("eMMC", 1, n) for n in COUNTS} | {("NAND", p, 1) for p in (32, 256, 512)}
    faults = [line for line in execution.stdout.splitlines() if line.startswith("Undo faults:")]
    expected_faults = "Undo faults: save=15 recovery_read=21 recovery_seek=24 corrupt=1120"
    assert faults == [expected_faults], faults
    nand_faults = [line for line in execution.stdout.splitlines() if line.startswith("NAND faults:")]
    assert nand_faults == ["NAND faults: recovery_read=339 recovery_seek=39 corrupt=196"],nand_faults
    nand_faults = nand_faults[0]
    return dict(compiler_command=command, binary_sha256=sha(binary), rows=rows,
                faults=faults[0], nand_faults=nand_faults,
                sanitize=args.sanitize)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="zf360-undo-") as temporary:
        runs = [run(Path(temporary), args)]
        sources = [APP/"zf_checkpoint.inc", APP/"tests/recovery_integrity.inc", APP/"zf_host.c", APP/"zf_host.h", APP/"zf_protocol.h", APP/"zf_transport.h",
                   APP/"tests/test_host.c", APP/"tests/test_undo_io.c", APP/"tests/run_tests.py",
                   Path(__file__).resolve(), ROOT/"app/nand_sha256.c", ROOT/"app/nand_sha256.h", ROOT/"app/nand_bus.h"]
        sources += sorted((APP/"tests/stubs").rglob("*.h"))
        sources += sorted((ROOT/"tests/storage_mocks").rglob("*.h"))
        report = dict(kind="production-zf-undo-io", measurement="host-mock operation counts; no physical timing",
                      source_sha256={str(p.relative_to(ROOT)): sha(p) for p in sources},
                      compiler=subprocess.check_output([os.environ.get("CC", "cc"), "--version"], text=True).splitlines()[0],
                      independent_journal_oracles=9, runs=runs,
                      limitations=["SD/console mocks; target wall time and heap/stack high-water unmeasured"])
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2)+"\n")
    print("Undo I/O: 9 independent journal oracles and fault sweeps passed")


if __name__ == "__main__":
    main()
