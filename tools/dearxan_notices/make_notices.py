# SPDX-License-Identifier: GPL-3.0-or-later
"""Step 6: writes third_party/dearxan/THIRD-PARTY.txt.

From notices.toml, dearxan's Cargo.toml (its default features), resolve.py's JSON list, the crates' licence files
(fetch_crates.py, dearxan's crates and the standard library's crates.io crates in one folder) and the files fetch_raw.py
stored (Rust's COPYRIGHT and LICENSE-MIT, compiler_builtins' and libm's LICENSE.txt, overrides' licences). A crate
offered under a choice of licences that includes MIT is used under MIT (its LICENSE-MIT); a crate under one licence
gets its one licence file; a crate with no licence file needs an [override] in notices.toml. Crates whose licence
texts are identical share one notice. Reads files only, apart from OUT.

usage: py -3.11 -I make_notices.py notices.toml <dearxan>/Cargo.toml RESOLVED.json CRATEDIR RAWDIR OUT
"""
import json
import os
import re
import sys
import tomllib

config = tomllib.load(open(sys.argv[1], 'rb'))
root_toml = tomllib.load(open(sys.argv[2], 'rb'))
resolved = json.load(open(sys.argv[3], encoding='utf-8'))
crates = sys.argv[4]
raw = sys.argv[5]
out_path = sys.argv[6]

dx = config['dearxan']
rust = config['rust']
overrides = config.get('override', {})
RUST = f"rust-lang__rust__{rust['commit']}__"


def read(path):
    with open(path, encoding='utf-8') as f:
        text = f.read().replace('\r\n', '\n')
    return '\n'.join(line.rstrip() for line in text.strip('\n').split('\n')) + '\n'


def raw_file(spec):
    return os.path.join(raw, spec.replace('/', '__'))


MIT_BODY = read(raw_file(f"rust-lang/rust/{rust['commit']}/LICENSE-MIT")).split('\n', 2)[2]


def used_under(lic):
    if lic == 'MIT' or 'MIT' not in re.split(r'\s+OR\s+|/|[()]', lic):
        if ' AND ' in lic or ' OR ' in lic or '/' in lic:
            sys.exit(f'{lic}: not a choice that includes MIT; write its notice by hand')
        return lic
    return 'MIT'


def licence_file(name, version, used):
    files = [f for f in os.listdir(os.path.join(crates, f'{name}-{version}')) if re.match(r'licen[cs]e', f, re.I)]
    if used == 'MIT':
        mit = [f for f in files if 'mit' in f.lower()]
        if mit:
            return mit[0]
    if len(files) == 1:
        return files[0]
    sys.exit(f'{name} {version}: cannot tell which of {files} is its {used} licence; add an [override]')


def entry(name, version, lic):
    used = used_under(lic)
    o = overrides.get(f'{name} {version}')
    if o and 'mit_copyright' in o:
        text = o['mit_copyright'] + '\n\n' + MIT_BODY.strip('\n') + '\n'
    elif o and 'raw' in o:
        text = read(raw_file(o['raw']))
    else:
        text = read(os.path.join(crates, f'{name}-{version}', licence_file(name, version, used)))
    return name, version, lic, used, text


def published_licence(name, version):
    pkg = tomllib.load(open(os.path.join(crates, f'{name}-{version}', 'Cargo.toml'), 'rb'))['package']
    return pkg['license']


DEARXAN = [entry(c['name'], c['version'], c['license']) for c in resolved]
STD_CRATES = []
for spec in rust['std_crates']:
    n, v = spec.split(' ')
    STD_CRATES.append(entry(n, v, published_licence(n, v)))

groups = {}
order = []
for name, version, published, used, t in DEARXAN + STD_CRATES:
    if t not in groups:
        groups[t] = []
        order.append(t)
    label = f'{name} {version}'
    if label not in groups[t]:
        groups[t].append(label)

defaults = ' and '.join(f'"{f}"' for f in root_toml.get('features', {}).get('default', []))
features = ', '.join(f'"{f}"' for f in dx['features'])
w = []
title = f"dearxan {dx['version']}: third-party notices"
w.append(title)
w.append('=' * len(title))
w.append('')
w.append(f"""Prepare to Co-op Edition for Dark Souls: Remastered links dearxan's release library (dearxan.lib from
dearxan-{dx['version']}.zip, https://github.com/tremwil/dearxan, fetched and SHA-256 checked by tools/fetch_dearxan.ps1) into
its dinput8.dll. dearxan itself is MIT OR Apache-2.0, {dx['copyright']}: see
dearxan-LICENSE-MIT.txt and dearxan-LICENSE-APACHE.txt (third_party/dearxan/LICENSE-MIT and LICENSE-APACHE in the
source).

The library is a Rust static library. Besides dearxan's own code it holds the compiled code of the crates listed
below and of the Rust standard library. Their notices follow; this file is part of the Remastered release
(dearxan-THIRD-PARTY.txt) and of the source (third_party/dearxan/THIRD-PARTY.txt).

How the list was made: dearxan's Cargo.lock and Cargo.toml at tag {dx['tag']} (commit
{dx['commit']}), and each crate's published Cargo.toml, resolved for the release build
(target {dx['target']}, features {features} with the defaults {defaults}; normal dependencies only:
procedural macros and build dependencies run in the compiler and are not in the library), then checked against the
crate names and source paths compiled into dearxan.lib. The library was built with Rust {rust['version']} (rustc commit
{rust['commit']}), whose paths it carries. Where a crate is offered under a choice of
licences, it is used here under the MIT License.""")
w.append('')
w.append('Crates compiled into dearxan.lib')
w.append('--------------------------------')
w.append('')
width = max(len(f'{n} {v}') for n, v, *_ in DEARXAN + STD_CRATES)
for n, v, published, used, _ in DEARXAN:
    note = '' if published == used else f'  (used under {used})'
    w.append(f'  {(n + " " + v).ljust(width)}  {published}{note}')
w.append('')
w.append('The Rust standard library')
w.append('-------------------------')
w.append('')
w.append(f"""From Rust {rust['version']} (rustc commit {rust['commit']}), for {dx['target']}: core,
alloc, std, panic_unwind, panic_abort, unwind, std_detect and windows_link (MIT OR Apache-2.0, used under MIT;
Copyright (c) The Rust Project Contributors), compiler_builtins {rust['compiler_builtins']} (MIT AND Apache-2.0 WITH LLVM-exception, with
the libm math code under MIT; its notice is below), and the crates the standard library takes from crates.io:""")
w.append('')
for n, v, published, used, _ in STD_CRATES:
    note = '' if published == used else f'  (used under {used})'
    w.append(f'  {(n + " " + v).ljust(width)}  {published}{note}')
w.append('')
w.append('')
w.append('=' * 100)
w.append('Notices')
w.append('=' * 100)

w.append('')
w.append('The Rust standard library (core, alloc, std, panic_unwind, panic_abort, unwind, std_detect, windows_link)')
w.append('-' * 100)
w.append('')
w.append(read(os.path.join(raw, RUST + 'COPYRIGHT')).split('Longer version:')[0].strip('\n'))
w.append('')
w.append(read(os.path.join(raw, RUST + 'LICENSE-MIT')).rstrip('\n'))

w.append('')
w.append(f"compiler_builtins {rust['compiler_builtins']} (library/compiler-builtins/LICENSE.txt)")
w.append('-' * 100)
w.append('')
w.append(read(os.path.join(raw, RUST + 'library__compiler-builtins__LICENSE.txt')).rstrip('\n'))
w.append('')
w.append('compiler_builtins: its libm math code (library/compiler-builtins/libm/LICENSE.txt)')
w.append('-' * 100)
w.append('')
w.append(read(os.path.join(raw, RUST + 'library__compiler-builtins__libm__LICENSE.txt')).rstrip('\n'))

for t in order:
    w.append('')
    w.append(', '.join(groups[t]))
    w.append('-' * 100)
    w.append('')
    w.append(t.rstrip('\n'))
w.append('')

with open(out_path, 'w', encoding='utf-8', newline='\n') as f:
    f.write('\n'.join(w))
print(f'wrote {out_path}: {len(order)} distinct licence texts for {len(DEARXAN)} + {len(STD_CRATES)} crates')
