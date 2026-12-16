#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Execute local compare checks and report SD data reads."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

APP = Path(__file__).resolve().parents[2]
ROOT = APP.parent
ROW = re.compile(r'Local compare sector=(\d+) pages=(\d+) oom=(\d+) reads=(\d+) console=(\d+) peak=(\d+)')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--output', type=Path, default=APP / 'tests/bench/results/local-compare-current.json')
    args = parser.parse_args()
    flags = ['-O2', '-g', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
             '-I' + str(ROOT / 'tests/storage_mocks'), '-I' + str(ROOT / 'app'),
             '-Dmalloc=zf_compare_test_malloc', '-Dfree=zf_compare_test_free']
    if args.sanitize:
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    with tempfile.TemporaryDirectory(prefix='zf360-local-compare-') as temp:
        binary = Path(temp) / 'compare'
        subprocess.run([args.cc, *flags, str(APP / 'zf_compare.c'),
                        str(APP / 'tests/test_local_compare.c'), '-o', str(binary)], check=True)
        output = subprocess.check_output([str(binary)], text=True, timeout=60)
        binary_sha = digest(binary)
    rows = []
    for match in ROW.finditer(output):
        row = dict(zip(('sector', 'pages', 'oom', 'sd_reads', 'console_reads', 'peak_bytes'),
                       map(int, match.groups())))
        rows.append(row)
    keys = {(sector, pages, oom) for sector in (512, 528) for oom in (0, 1, 2)
            for pages in (1, 7, 8, 9, 31, 32, 33, 63, 64, 65)}
    assert len(rows) == 60 and {(r['sector'], r['pages'], r['oom']) for r in rows} == keys
    assert all(r['sd_reads'] <= r['pages'] for r in rows)
    assert 'Local compare faults: 7772 plus 5 invalid inputs and 2 optional-callback cases passed' in output
    paths = [Path(__file__).resolve(), APP / 'zf_compare.c', APP / 'zf_compare.h',
             APP / 'zeroflasher360.c', ROOT / 'application.fam', ROOT / 'app/nand_paths.h', APP / 'tests/test_local_compare.c',
             ROOT / 'app/nand_bus.h', ROOT / 'app/nand_backup.h', ROOT / 'app/nand_optional_alloc.h', ROOT / 'app/nand_page_buffer.h',
             ROOT / 'tests/optional_alloc_mock.c', ROOT / 'tests/optional_alloc_mock.h',
             ROOT / 'tests/storage_mocks/core/kernel.h', ROOT / 'tests/storage_mocks/core/memmgr_heap.h',
             ROOT / 'tests/storage_mocks/storage/storage.h']
    report = dict(kind='Executed local compare SD data-read counts; not device speed',
                  compiler=subprocess.check_output([args.cc, '--version'], text=True).splitlines()[0],
                  sanitized=args.sanitize, binary_sha256=binary_sha,
                  source_sha256={str(p.relative_to(ROOT)): digest(p) for p in paths},
                  memory_modes={'0': 'largest guarded batch', '1': 'allocator refuses all', '2': 'contiguous space limited to eight-page tier'},
                  rows=rows, fault_cases=7772, invalid_inputs=5, optional_callback_cases=2,
                  stdout=output,
                  limits='Storage status and final-size guards add metadata calls. Allocation, CPU/SD/OS elapsed time and physical Pico comparison unmeasured.')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(f'Local compare:60 healthy +7772 faults passed; {args.output}')


if __name__ == '__main__':
    main()
