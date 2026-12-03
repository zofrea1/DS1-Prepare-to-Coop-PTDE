# SPDX-License-Identifier: GPL-3.0-or-later
"""Step 1: the crates that could be compiled into dearxan's library, an upper bound for fetch_crates.py.

Walks Cargo.lock from every dependency of dearxan's Cargo.toml (normal and target-specific). Cargo.lock's lists are the
union over features, targets and dev-dependencies of the whole workspace, so this includes crates the release library
does not hold; resolve.py narrows it down. Prints "name version" per line. Reads files only.

usage: py -3.11 -I lock_closure.py <dearxan>/Cargo.lock <dearxan>/Cargo.toml > candidates.txt
"""
import sys
import tomllib

lock = tomllib.load(open(sys.argv[1], 'rb'))
root = tomllib.load(open(sys.argv[2], 'rb'))
pkgs = {}
for p in lock['package']:
    pkgs.setdefault(p['name'], []).append(p)


def find(spec):
    parts = spec.split(' ')
    cands = pkgs[parts[0]]
    if len(parts) > 1:
        cands = [p for p in cands if p['version'] == parts[1]]
    return cands[0]


# The root's normal dependencies (not its dev-dependencies), at the versions its own entry in the lock names.
root_entry = find(root['package']['name'])
tables = [root.get('dependencies', {})] + [t.get('dependencies', {}) for t in root.get('target', {}).values()]
names = set()
for table in tables:
    for key, spec in table.items():
        names.add(spec.get('package', key) if isinstance(spec, dict) else key)
start = [find(d) for d in root_entry.get('dependencies', []) if d.split(' ')[0] in names]
seen = {}
stack = list(start)
while stack:
    p = stack.pop()
    key = (p['name'], p['version'])
    if key in seen:
        continue
    seen[key] = p
    stack += [find(d) for d in p.get('dependencies', [])]
for n, v in sorted(seen):
    if 'source' in seen[(n, v)]:  # registry crates only; workspace members (test helpers) are not published
        print(f'{n} {v}')
