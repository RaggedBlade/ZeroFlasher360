#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Count production ZfHost copy requests during recovery; no physical timing."""
import argparse
import csv
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile

import bench_undo

APP, ROOT = bench_undo.APP, bench_undo.ROOT
PROBE = APP/"tests/bench/host_copy_probe.h"


def digest(path):
    return bench_undo.sha(path)


def run(output, args):
    cc = os.environ.get("CC", "cc")
    flags = ["-O2", "-g", "-std=c11", "-Wall", "-Wextra", "-Werror"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    flags += ["-I"+str(APP/"tests/stubs"), "-I"+str(ROOT/"tests/storage_mocks"), "-I"+str(ROOT/"app")]
    host = output/"host.o"
    commands = [[cc, *flags, "-include", str(PROBE), "-c", str(APP/"zf_host.c"), "-o", str(host)]]
    subprocess.run(commands[-1], check=True)
    symbols = subprocess.check_output(["nm", "-u", str(host)], text=True).split()
    assert any(s.lstrip("_") == "host_memcpy" for s in symbols), "copy probe missing"
    assert not any(s.lstrip("_") == "memcpy" for s in symbols), "unwrapped memcpy"
    binary = output/"copies"
    commands.append([cc, *flags, str(APP/"tests/test_recovery_copy.c"), str(host),
                     str(ROOT/"app/nand_sha256.c"), "-o", str(binary)])
    subprocess.run(commands[-1], check=True)
    result = subprocess.run([str(binary), str(output)], text=True, capture_output=True)
    if result.returncode:
        raise RuntimeError(result.stderr[-3000:] + result.stdout[-3000:])
    lines = [line[5:] for line in result.stdout.splitlines() if line.startswith("COPY,")]
    rows = list(csv.DictReader(io.StringIO("\n".join(lines))))
    assert len(rows) == 12
    for row in rows:
        for key in row.keys() - {"media", "journal_file"}:
            row[key] = int(row[key])
        n, p = row["records"], row["block_pages"]
        emmc = row["media"] == "eMMC"
        assert row["copy_calls"] == (3+6*n if emmc else 3+2*n), row
        assert row["copy_bytes"] == 88 + (136*n if emmc else 64*n), row
        expected = dict(sd_reads=6+5*n, sd_read_bytes=280+256+1288*n, seeks=6*n+6, console_reads=n,
                        writes=n, erases=0, sd_writes=3*n+3, syncs=3*n+3) if emmc else dict(
                            sd_reads=6+n*(3*p//8+7), sd_read_bytes=280+256+n*(1584*p+264), seeks=6+7*n,
                            console_reads=8+n*(2*p+4), writes=p*n, erases=n, sd_writes=3+n*(p//8+4), syncs=3+3*n)
        assert all(row[k] == v for k,v in expected.items()), row
        oracle = bench_undo.golden(row["media"], p, n) if emmc or n == 1 else bench_undo.multiple_journal(n)
        image = output/row["journal_file"]
        assert image.read_bytes() == oracle
        row["journal_sha256"] = digest(image)
    keys = {(r["media"],r["block_pages"],r["records"]) for r in rows}
    assert keys == {("eMMC",1,n) for n in (1,2,8,32,65,129)} | {("NAND",p,n) for p,n in ((32,1),(256,1),(512,1),(32,2),(32,7),(32,15))}
    assert "Undo faults: save=15 recovery_read=21 recovery_seek=24 corrupt=1120" in result.stdout.splitlines()
    return dict(rows=rows, commands=commands, host_object_sha256=digest(host),
                binary_sha256=digest(binary), host_object_sanitized=args.sanitize,
                inherited_undo_fault_sweeps_passed=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="zf360-recovery-copy-") as temporary:
        runs = [run(Path(temporary), args)]
        paths = [APP/"zf_checkpoint.inc",APP/"tests/recovery_integrity.inc",Path(__file__).resolve(), PROBE, APP/"tests/test_recovery_copy.c", APP/"tests/test_undo_io.c",
                 APP/"tests/test_host.c", APP/"tests/bench/bench_undo.py",
                 APP/"zf_host.c", APP/"zf_host.h", APP/"zf_transport.h", APP/"zf_protocol.h",
                 APP/"shared/flash.c", APP/"zf_transport.c", ROOT/"app/nand_bus.c", ROOT/"app/nand_bus.h",
                 ROOT/"app/nand_sha256.c", ROOT/"app/nand_sha256.h"]
        paths += sorted((APP/"tests/stubs").rglob("*.h")) + sorted((ROOT/"tests/storage_mocks").rglob("*.h"))
        report = dict(kind=__doc__, sanitized=args.sanitize, runs=runs,
                      source_sha256={str(p.relative_to(ROOT)):digest(p) for p in paths},
                      compiler=subprocess.check_output([os.environ.get("CC","cc"),"--version"],text=True).splitlines()[0],
                      limits=["Counts explicit production-host memcpy requests with a test-only forced-include probe, not CPU time.",
                              "Only ZfHost is instrumented; console/SD/SHA copies are excluded.",
                              "Native nm verifies the probe binding; release ARM code must be checked separately.",
                              "No physical SD/OS/USB timing or PicoFlasher speed ratio."])
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2)+"\n")
    print("Recovery copies: 12 independent journal cases and inherited fault sweeps passed")


if __name__ == "__main__":
    main()
