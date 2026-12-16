#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Source-bound undo workspace qualification; operation counts, not device timing."""
import argparse
import csv
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import bench_undo as undo

APP, ROOT, sha = undo.APP, undo.ROOT, undo.sha
CASES = [("eMMC", 1, n) for n in undo.COUNTS] + [("NAND", p, n) for p,n in ((32,1),(256,1),(512,1),(32,2),(32,7),(32,15))]

def expected_trace(media, pages, records, batch, whole=False):
    events = [("W",0,24),("Y",)]
    for i in range(records):
        start = 24 + i*(548 if media == "eMMC" else 36+pages*528)
        events.append(("S",start))
        header = [("S",0),("R",0,24)] if i == 0 else []
        if media == "eMMC" or whole:
            size = 548 if media == "eMMC" else 36+pages*528
            events += [("W",start,size),("Y",),*header,("S",start),("R",start,size)]
        else:
            body = [(start+4+p*528,min(batch,pages-p)*528) for p in range(0,pages,batch)]
            spans = [(start,4),*body,(start+4+pages*528,32)]
            events += [("W",*span) for span in spans] + [("Y",),*header,("S",start)] + [("R",*span) for span in spans]
        footer = start + (548 if media == "eMMC" else 36+pages*528) - 32
        events += [("S",footer),("R",footer,32)]
    return events

def run(out, sanitize):
    cc = os.environ.get("CC","cc")
    flags = ["-O2","-g","-std=c11","-Wall","-Wextra","-Werror"]
    if sanitize: flags += ["-fsanitize=address,undefined","-fno-sanitize-recover=all"]
    includes = ["-I"+str(APP/"tests/stubs"),"-I"+str(ROOT/"tests/storage_mocks"),"-I"+str(ROOT/"app")]
    host = out/"host.o"
    commands = [[cc, *flags, *includes, "-include", str(APP/"tests/bench/journal_alloc_probe.h"),
                 "-c", str(APP/"zf_host.c"), "-o", str(host)]]
    subprocess.run(commands[-1], check=True)
    symbols = subprocess.check_output(["nm", "-u", str(host)], text=True)
    names = {line.split()[-1].lstrip("_") for line in symbols.splitlines() if line.strip()}
    assert {"journal_probe_malloc", "journal_probe_free"} <= names
    assert names.isdisjoint({"malloc", "free"})
    binary = out/"journal-test"
    commands.append([cc, *flags, *includes, str(APP/"tests/test_journal_buffer.c"), str(host),
                     str(ROOT/"app/nand_sha256.c"), "-o", str(binary)])
    subprocess.run(commands[-1],check=True)
    result = subprocess.run([str(binary),str(out)],check=True,capture_output=True,text=True)
    lines = result.stdout.splitlines()
    rows = list(csv.DictReader(io.StringIO("\n".join(s[8:] for s in lines if s.startswith("JOURNAL,")))))
    assert len(rows) == 28
    traces = {}
    for row in rows:
        for key in row.keys()-{"mode","media","journal_file"}: row[key] = int(row[key])
        media,p,n = row["media"],row["block_pages"],row["records"]
        batch = 32 if row["mode"] != "refused" and media == "NAND" else 8
        whole = row["mode"] == "available" and media == "NAND" and p == 32
        requests = 1 if media == "eMMC" or whole else p//batch+2
        expected = dict(batch=batch,save_reads=n*(requests+2)+2,
                        save_read_bytes=(n*(36+p*528) if media == "NAND" else n*548)+152+(32+256)*n,
                        save_writes=2+n*(requests+1),
                        syncs=2*n+2,seeks=5*n+3,console_reads=n*(3*p+5) if media == "NAND" else 3*n,
                        programs=n,erases=n if media == "NAND" else 0,
                        allocations=n if batch == 32 else 0,releases=n if batch == 32 else 0,
                        wiped_bytes=n*(16932 if whole else 16896) if batch == 32 else 0)
        assert all(row[k] == value for k,value in expected.items()),(row,expected)
        image,trace = out/row["journal_file"],out/(row["journal_file"]+".save.trace")
        oracle = undo.multiple_journal(n) if media == "NAND" and n > 1 else undo.golden(media,p,n)
        assert image.read_bytes() == oracle,(row,"independent journal oracle")
        events = [(parts[0],*map(int,parts[1:])) for line in trace.read_text().splitlines() if line and (parts:=line.split(","))]
        assert events == expected_trace(media,p,n,batch,whole),(row,"access trace")
        row["journal_sha256"] = sha(image)
        traces[row["journal_file"]] = dict(sha256=sha(trace),csv=trace.read_text())
    assert {(r["mode"],r["media"],r["block_pages"],r["records"]) for r in rows} == ({(m,*case) for m in ("available","refused") for case in CASES} | {("compact","NAND",32,n) for n in (1,2,7,15)})
    faults = [line for line in lines if line.startswith("Journal faults:")]
    expected_faults = ("Journal faults: writes=145 reads=145 syncs=14 seeks=21 short_reads=38444 "
                       "short_writes=38444 console=4903 cancel=5057 guard=10")
    assert faults == [expected_faults],faults
    return dict(commands=commands,host_object_sha256=sha(host),binary_sha256=sha(binary),rows=rows,traces=traces,faults=faults[0],stdout=result.stdout)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize",action="store_true")
    parser.add_argument("--output",required=True,type=Path)
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="zf360-journal-") as temporary:
        runs = [run(Path(temporary), args.sanitize)]
        paths = [ROOT / "application.fam", ROOT / "app/nand_paths.h"]
        paths += [APP/name for name in (
            "zeroflasher360.c", "zf_usb.c", "zf_transport.c", "shared/flash.c",
            "zf_checkpoint.inc", "tests/recovery_integrity.inc", "zf_host.c", "zf_host.h", "zf_protocol.h", "zf_transport.h",
            "tests/test_host.c", "tests/test_undo_io.c", "tests/test_journal_header.c",
            "tests/test_journal_buffer.c", "tests/bench/journal_alloc_probe.h",
            "tests/bench/bench_undo.py", "tests/bench/bench_journal_buffer.py", "tests/run_tests.py")]
        paths += [ROOT/name for name in ("app/nand_optional_alloc.h","app/nand_bus.h","app/nand_sha256.c","app/nand_sha256.h","tests/optional_alloc_mock.c","tests/optional_alloc_mock.h")]
        paths += sorted((APP/"tests/stubs").rglob("*.h"))+sorted((ROOT/"tests/storage_mocks").rglob("*.h"))
        report = dict(kind=__doc__, sanitize=args.sanitize, runs=runs,
                      source_sha256={str(p.relative_to(ROOT)):sha(p) for p in paths},
                      limits=["Each journal includes one 24-byte header read and seek after the first record sync.",
                              "Host mocks measure operation counts only.",
                              "Optional workspace is 16896 or 16932 bytes plus allocator overhead."])
        args.output.parent.mkdir(parents=True,exist_ok=True)
        args.output.write_text(json.dumps(report,indent=2)+"\n")
    print("Journal buffer: 28 independent oracles, allocation, cleanup and failure sweeps passed")


if __name__=="__main__": main()
