# SPDX-License-Identifier: GPL-3.0-or-later
"""Step 2: downloads crates from static.crates.io and keeps only their Cargo.toml and licence files.

Each .crate archive is checked against the checksum in the given Cargo.lock before anything is taken from it; only
Cargo.toml and the top-level LICENSE / COPYING / COPYRIGHT / NOTICE / AUTHORS files are written, as
OUTDIR/<name>-<version>/<file>. Nothing in a crate is run. Use a fresh empty folder outside the repository.

usage: py -3.11 -I fetch_crates.py Cargo.lock OUTDIR (--list FILE | "name version" ...)
"""
import hashlib
import io
import os
import re
import sys
import tarfile
import tomllib
import urllib.request

lock = tomllib.load(open(sys.argv[1], 'rb'))
out = sys.argv[2]
specs = sys.argv[3:]
if specs[:1] == ['--list']:
    specs = [line.strip() for line in open(specs[1], encoding='utf-8') if line.strip()]
sums = {(p['name'], p['version']): p.get('checksum') for p in lock['package']}
keep = re.compile(r'^(Cargo\.toml|(LICEN[CS]E|COPYING|COPYRIGHT|NOTICE|AUTHORS)[^/]*)$', re.I)
failed = 0
for spec in specs:
    name, version = spec.split(' ')
    dest = os.path.join(out, f'{name}-{version}')
    if os.path.isdir(dest):
        continue
    want = sums.get((name, version))
    if not want:
        print(f'{name} {version}: not in {sys.argv[1]} (no checksum to check against)')
        failed += 1
        continue
    url = f'https://static.crates.io/crates/{name}/{name}-{version}.crate'
    req = urllib.request.Request(url, headers={'User-Agent': 'licence-notice-check/1.0'})
    data = urllib.request.urlopen(req, timeout=60).read()
    got = hashlib.sha256(data).hexdigest()
    if want != got:
        print(f'{name} {version}: checksum mismatch ({got}, Cargo.lock says {want}); skipped')
        failed += 1
        continue
    os.makedirs(dest)
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as tf:
        for m in tf.getmembers():
            if not m.isfile():
                continue
            parts = m.name.split('/')
            if len(parts) != 2 or not keep.match(parts[1]):
                continue
            with open(os.path.join(dest, parts[1]), 'wb') as f:
                f.write(tf.extractfile(m).read())
    print(f'{name} {version}: {sorted(os.listdir(dest))}')
sys.exit(1 if failed else 0)
