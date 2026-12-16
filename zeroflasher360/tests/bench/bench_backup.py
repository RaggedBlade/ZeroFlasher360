#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Execute production backup code; count SD calls and verify independent bytes/hashes."""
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
ROW = re.compile(r'Backup batch sector=(\d+) pages=(\d+) oom=(\d+) writes=(\d+) reads=(\d+) console=(\d+) peak=(\d+) sha=([0-9a-f]{64}) total_reads=(\d+) total_writes=(\d+)')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cc, flags, backup, directory):
    binary = directory / 'current'
    sources = ['nand_publish.c', 'nand_program_action.c', 'nand_write_record.c',
               'nand_session.c', 'nand_program.c', 'nand_image.c', 'nand_sha256.c']
    command = [cc, *flags, *map(str, (ROOT / 'app' / name for name in sources)),
               str(APP / 'tests/test_backup_batch.c'), str(backup), '-o', str(binary)]
    subprocess.run(command, check=True, capture_output=True, text=True)
    output = subprocess.check_output([str(binary)], text=True, timeout=60)
    rows = []
    for match in ROW.finditer(output):
        row = dict(zip(('sector', 'pages', 'oom', 'writes', 'reads', 'console', 'peak'),
                       map(int, match.groups()[:7])))
        row['sha256'] = match[8]
        row['total_reads'], row['total_writes'] = int(match[9]), int(match[10])
        expected = b''.join(bytes((page * 17 + i * 3) & 255 for i in range(row['sector']))
                            for page in range(row['pages']))
        assert row['sha256'] == hashlib.sha256(expected).hexdigest(), 'independent digest mismatch'
        rows.append(row)
    expected_keys = {(sector, pages, oom) for sector in (512, 528)
                     for pages in (1, 7, 8, 9, 31, 32, 33, 63, 64, 65) for oom in (0, 1, 2)}
    assert len(rows) == 60 and {(r['sector'], r['pages'], r['oom']) for r in rows} == expected_keys
    faults = re.search(r'Backup batch faults: (\d+) interrupted/corrupt/cancelled cases passed', output)
    assert faults and int(faults[1]) == 1148
    return dict(rows=rows, fault_cases=int(faults[1]),
                binary_sha256=digest(binary), object_sha256=digest(backup), stdout=output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--publication-buffer', type=int, choices=(512, 4096, 16384), default=512)
    parser.add_argument('--output', type=Path, default=APP / 'tests/bench/results/backup-comparison-current.json')
    args = parser.parse_args()
    flags = ['-O2', '-g', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
             '-I' + str(ROOT / 'tests/handoff_mocks'), '-I' + str(ROOT / 'tests/storage_mocks'),
             '-I' + str(ROOT / 'app')]
    if args.publication_buffer != 512:
        flags += [f'-DNAND_PUBLISH_BUFFER_BYTES={args.publication_buffer}']
    if args.sanitize:
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    with tempfile.TemporaryDirectory(prefix='zf360-backup-') as temp:
        directory = Path(temp)
        current_object = directory / 'backup.o'
        subprocess.run([args.cc, *flags, '-Dmalloc=nand_test_buffer_alloc', '-Dfree=nand_test_buffer_free',
                        '-c', str(ROOT / 'app/nand_backup.c'), '-o', str(current_object)], check=True)
        current = run(args.cc, flags, current_object, directory)
    paths = [Path(__file__).resolve(), APP / 'tests/test_backup_batch.c',
             ROOT / 'tests/test_program_adapter.c', ROOT / 'tests/optional_alloc_mock.c',
             ROOT / 'tests/optional_alloc_mock.h', ROOT / 'app/nand_optional_alloc.h', ROOT / 'app/nand_page_buffer.h',
             *(ROOT / 'app' / name for name in
             ('nand_backup.c', 'nand_publish.c', 'nand_program_action.c', 'nand_write_record.c',
              'nand_session.c', 'nand_program.c', 'nand_image.c', 'nand_sha256.c'))]
    paths += sorted((ROOT / 'tests/storage_mocks').rglob('*.h'))
    paths += sorted((ROOT / 'tests/handoff_mocks').rglob('*.h'))
    report = dict(kind='Executed backup SD request counts; not device timing',
                  compiler=subprocess.check_output([args.cc, '--version'], text=True).splitlines()[0],
                  sanitized=args.sanitize, publication_buffer_bytes=args.publication_buffer,
                  source_sha256={str(p.relative_to(ROOT)): digest(p) for p in paths},
                  memory_modes={'0': 'largest guarded batch', '1': 'allocator refuses all', '2': 'contiguous space limited to eight-page tier'},
                  current=current,
                  limits='Staging counters cover initial save/second console comparison; total counters include image publication and both file hashes. No physical throughput or Pico speed ratio is measured.')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(f'Backup: 60 byte/hash cases + 1148 faults passed; {args.output}')


if __name__ == '__main__':
    main()
