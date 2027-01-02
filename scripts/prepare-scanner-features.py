#!/usr/bin/env python3
"""Prepare a verified, CPU-only AKAZE subset, never another stitcher or CV runtime."""
import hashlib
import json
from pathlib import Path
import shutil
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]


def prepare():
    lock = json.loads((ROOT / 'native/scanner/akaze.lock.json').read_text())
    cache = ROOT / '.deps/scanner-akaze'
    original = ROOT / '.deps/opencv-cv1826-s-source'
    for relative, entry in lock['files'].items():
        target = cache / relative

        def verified(path):
            return (path.is_file() and path.stat().st_size == entry['bytes'] and
                    hashlib.sha256(path.read_bytes()).hexdigest() == entry['sha256'])

        if verified(target):
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=target.parent) as scratch:
            pending = Path(scratch) / 'verified'
            if verified(original / relative):
                shutil.copy2(original / relative, pending)
            else:
                with urllib.request.urlopen(lock['raw_prefix'] + relative, timeout=60) as response:
                    data = response.read(entry['bytes'] + 1)
                pending.write_bytes(data)
            if not verified(pending):
                raise ValueError('AKAZE source integrity mismatch: ' + relative)
            pending.replace(target)
    # Maintained shims live in the project, upstream algorithm sources are
    # copied verbatim. No generated dependency is patched in place.
    for name in ('precomp.hpp', 'opencl_kernels_features2d.hpp'):
        data = (ROOT / 'native/scanner/akaze' / name).read_bytes()
        target = cache / 'modules/features2d/src' / name
        if target.is_file() and target.read_bytes() == data:
            continue
        with tempfile.TemporaryDirectory(dir=target.parent) as scratch:
            pending = Path(scratch) / 'shim'
            pending.write_bytes(data)
            pending.replace(target)
    print('CPU-only AKAZE source subset and license hashes verified.')


if __name__ == '__main__':
    prepare()
