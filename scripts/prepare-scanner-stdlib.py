#!/usr/bin/env python3
"""Paired C++17 library headers and runtime with an older device libc baseline."""
import hashlib
import json
import pathlib
import subprocess
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[1]
LOCK = json.loads((ROOT / 'native/scanner/stdlib.lock.json').read_text())
DEST = ROOT / '.deps/scanner-stdlib'
CACHE = DEST / 'archives'
CACHE.mkdir(parents=True, exist_ok=True)
for entry in LOCK['archives']:
    archive = CACHE / entry['filename']
    if not archive.exists():
        temporary = archive.with_suffix('.download')
        try:
            with urllib.request.urlopen(entry['url'], timeout=60) as source, temporary.open('wb') as target:
                count = 0
                while chunk := source.read(65536):
                    count += len(chunk)
                    if count > entry['bytes']:
                        raise ValueError('Scanner standard library archive exceeds locked size')
                    target.write(chunk)
            if hashlib.sha256(temporary.read_bytes()).hexdigest() != entry['sha256']:
                raise ValueError('Scanner standard library archive checksum mismatch')
            temporary.replace(archive)
        finally:
            temporary.unlink(missing_ok=True)
    if archive.stat().st_size != entry['bytes'] or hashlib.sha256(archive.read_bytes()).hexdigest() != entry['sha256']:
        raise ValueError('Scanner standard library cache checksum mismatch')
    marker = DEST / (entry['sha256'] + '.extracted')
    if not marker.exists():
        subprocess.run(['dpkg-deb', '--extract', str(archive), str(DEST)], check=True)
        marker.touch()
runtime = DEST / LOCK['runtime']['path']
if hashlib.sha256(runtime.read_bytes()).hexdigest() != LOCK['runtime']['sha256']:
    raise ValueError('Scanner standard library runtime checksum mismatch')
for relative in LOCK['headers']:
    if not (DEST / relative).is_dir():
        raise ValueError('Scanner standard library headers missing')
print('Scanner paired C++ headers/runtime verified; GLIBC baseline ' + LOCK['glibc_max'])
