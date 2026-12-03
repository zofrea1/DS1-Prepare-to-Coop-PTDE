# SPDX-License-Identifier: GPL-3.0-or-later
"""Step 5 (a check): what lib/dearxan.lib itself says it holds.

Prints the compiler's commit (the /rustc/<commit>/ paths), the crates.io source paths compiled in
(<crate>-<version>, including the standard library's own crates.io dependencies under /rust/deps/), and the crate
names in its Rust (v0) symbol names. Every crate named here must be in resolve.py's list or notices.toml's
std_crates; a crate in the list but not named here may still be compiled in (inlined generics, macros). Reads the file
only.

usage: py -3.11 -I lib_crates.py dearxan.lib
"""
import collections
import re
import sys

data = open(sys.argv[1], 'rb').read()

commits = collections.Counter(m.group(1).decode() for m in re.finditer(rb'/rustc/([0-9a-f]{40})/', data))
print('== compiler commit(s) in source paths')
for c, n in commits.most_common():
    print(f'{c} ({n} paths)')

paths = collections.Counter()
for m in re.finditer(rb'index\.crates\.io-[0-9a-f]+[\\/]([A-Za-z0-9_.+-]+?)-(\d+\.\d+\.\d+[A-Za-z0-9.+-]*)[\\/]', data):
    paths[f'{m.group(1).decode()} {m.group(2).decode()}'] += 1
print('== crates.io source paths (dearxan\'s dependencies)')
for k in sorted(paths):
    print(k)

std_deps = sorted({f'{m.group(1).decode()} {m.group(2).decode()}'
                   for m in re.finditer(rb'/rust/deps[\\/]([A-Za-z0-9_.+-]+?)-(\d+\.\d+\.\d+)', data)})
print('== the standard library\'s crates.io dependencies (/rust/deps/)')
for k in std_deps:
    print(k)

roots = collections.Counter()
for m in re.finditer(rb'_R[A-Za-z0-9_]{4,400}', data):
    for c in re.finditer(rb'Cs[0-9A-Za-z]*_(\d+)', m.group(0)):
        n = int(c.group(1))
        name = m.group(0)[c.end():c.end() + n]
        if len(name) == n and re.fullmatch(rb'[A-Za-z_][A-Za-z0-9_]*', name):
            roots[name.decode()] += 1
print('== crate names in symbols (count)')
for k in sorted(roots):
    print(f'{k} ({roots[k]})')
