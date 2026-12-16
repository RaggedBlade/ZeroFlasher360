#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Execute ZeroFlasher360's adaptive publisher and verify its SD requests and file contents."""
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
ROW = re.compile(r'Publish batch file=(\d+) bytes=(\d+) oom=(\d+) reads=(\d+) writes=(\d+) read_bytes=(\d+) peak=(\d+) sha=([0-9a-f]{64})')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cc, flags, publisher, directory):
    binary = directory / 'current'
    subprocess.run([cc, *flags, str(ROOT / 'app/nand_sha256.c'),
                    str(APP / 'tests/test_publish_batch.c'), str(publisher), '-o', str(binary)],
                   check=True, capture_output=True, text=True)
    output = subprocess.check_output([str(binary)], text=True, timeout=60)
    rows = []
    for match in ROW.finditer(output):
        row = dict(zip(('file', 'bytes', 'oom', 'reads', 'writes', 'read_bytes', 'peak'),
                       map(int, match.groups()[:7])))
        row['sha256'] = match[8]
        expected = bytes((i * 29 + i // 7) & 255 for i in range(row['bytes']))
        assert row['sha256'] == hashlib.sha256(expected).hexdigest()
        rows.append(row)
    keys = {(mode, size, oom) for mode in (0, 1) for oom in (0, 1, 2)
            for size in (0, 1, 511, 512, 513, 2048, 4095, 4096, 4097, 8191, 8192, 8193, 16383, 16384, 16385, 32767, 32768, 32769, 65535, 65536, 65537)}
    assert len(rows) == 126 and {(r['file'], r['bytes'], r['oom']) for r in rows} == keys
    faults = re.search(r'Publish batch faults: positive=(\d+) operations=(\d+) cancellations=(\d+)', output)
    matrix = tuple(map(int, faults.groups())) if faults else None
    assert matrix == (180, 17427, 4884)
    assert 'Publication guarded-memory fallback: 4 cases passed' in output
    return dict(rows=rows, fault_matrix=matrix, binary_sha256=digest(binary),
                object_sha256=digest(publisher), stdout=output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--output', type=Path, default=APP / 'tests/bench/results/publish-comparison-current.json')
    args = parser.parse_args()
    flags = ['-O2', '-g', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic',
             '-I' + str(ROOT / 'tests/storage_mocks'), '-I' + str(ROOT / 'app')]
    if args.sanitize:
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    with tempfile.TemporaryDirectory(prefix='zf360-publish-') as temp:
        directory = Path(temp)
        obj = directory / 'publish.o'
        subprocess.run([args.cc, *flags, '-DNAND_PUBLISH_BUFFER_BYTES=16384',
                        '-Dmalloc=nand_pub_test_alloc', '-Dfree=nand_pub_test_free',
                        '-c', str(ROOT / 'app/nand_publish.c'), '-o', str(obj)], check=True)
        current = run(args.cc, flags, obj, directory)
    paths = [Path(__file__).resolve(), APP / 'tests/test_publish_batch.c',
             APP / 'shared/flash.c', ROOT / 'tests/test_publication.c',
             ROOT / 'tests/optional_alloc_mock.c', ROOT / 'tests/optional_alloc_mock.h',
             ROOT / 'app/nand_optional_alloc.h',
             *(ROOT / 'app' / name for name in ('nand_publish.c', 'nand_publish.h', 'nand_sha256.c', 'nand_sha256.h'))]
    paths += sorted((ROOT / 'tests/storage_mocks').rglob('*.h'))
    report = dict(kind='Executed publication SD request counts; not device timing',
                  compiler=subprocess.check_output([args.cc, '--version'], text=True).splitlines()[0],
                  sanitized=args.sanitize, publication_buffer_bytes=16384,
                  source_sha256={str(p.relative_to(ROOT)): digest(p) for p in paths},
                  memory_modes={'0': 'largest guarded buffer', '1': 'provider refuses all', '2': 'provider refuses requests above 4096'},
                  current=current,
                  limits='Copy plus independent destination/stage hashes retained. No physical speed or Pico ratio measured.')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(f'Publication: 126 byte/hash cases + 17427 operation faults +4884 cancellations passed; {args.output}')


if __name__ == '__main__':
    main()
