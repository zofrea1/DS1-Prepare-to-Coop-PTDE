# SPDX-License-Identifier: GPL-3.0-or-later
"""Step 4: fetches files from raw.githubusercontent.com (the Rust repository's licence files at the compiler's commit,
the licence of a crate that ships none) into OUTDIR as owner__repo__ref__path. Text is only stored, never run.

usage: py -3.11 -I fetch_raw.py OUTDIR owner/repo/ref/path ...
"""
import os
import sys
import urllib.error
import urllib.request

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
failed = 0
for spec in sys.argv[2:]:
    url = 'https://raw.githubusercontent.com/' + spec
    try:
        req = urllib.request.Request(url, headers={'User-Agent': 'licence-notice-check/1.0'})
        data = urllib.request.urlopen(req, timeout=60).read()
    except urllib.error.HTTPError as e:
        print(f'{spec}: HTTP {e.code}')
        failed += 1
        continue
    with open(os.path.join(out, spec.replace('/', '__')), 'wb') as f:
        f.write(data)
    print(f'{spec}: {len(data)} bytes')
sys.exit(1 if failed else 0)
