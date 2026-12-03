# SPDX-License-Identifier: GPL-3.0-or-later
"""Step 3: which crates are compiled into dearxan's release library.

A small Cargo feature resolver (resolver 2) for one target (notices.toml: x86_64-pc-windows-msvc), from the crates'
published Cargo.toml files (fetch_crates.py) and dearxan's Cargo.lock, starting from dearxan's Cargo.toml with the
features of notices.toml and its defaults. Normal dependencies only: procedural macros run in the compiler, so neither
they nor their dependencies reach the library; build and dev dependencies are left out too. Writes a JSON list of the
compiled crates (name, version, licence, which crates pull it in) and prints a table. Reads files only.

usage: py -3.11 -I resolve.py notices.toml <dearxan>/Cargo.lock <dearxan>/Cargo.toml CRATEDIR OUT.json
"""
import json
import os
import re
import sys
import tomllib

config = tomllib.load(open(sys.argv[1], 'rb'))
lock = tomllib.load(open(sys.argv[2], 'rb'))
root_toml = tomllib.load(open(sys.argv[3], 'rb'))
crate_dir = sys.argv[4]
out_json = sys.argv[5]
if config['dearxan']['target'] != 'x86_64-pc-windows-msvc':
    sys.exit('resolve.py knows the cfg values of x86_64-pc-windows-msvc only (CFG below)')

lock_pkgs = {(p['name'], p['version']): p for p in lock['package']}
by_name = {}
for p in lock['package']:
    by_name.setdefault(p['name'], []).append(p['version'])

CFG = {
    'target_os': 'windows', 'target_family': 'windows', 'target_arch': 'x86_64', 'target_env': 'msvc',
    'target_vendor': 'pc', 'target_pointer_width': '64', 'target_endian': 'little', 'panic': 'unwind',
}
CFG_FLAGS = {'windows'}
HAS_ATOMIC = {'8', '16', '32', '64', 'ptr'}
TARGET_FEATURES = {'sse', 'sse2', 'fxsr'}


def split_args(s):
    out, depth, cur = [], 0, ''
    for ch in s:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == ',' and depth == 0:
            out.append(cur)
            cur = ''
        else:
            cur += ch
    if cur.strip():
        out.append(cur)
    return out


def cfg_eval(expr):
    expr = expr.strip()
    m = re.fullmatch(r'(all|any|not)\((.*)\)', expr, re.S)
    if m:
        args = split_args(m.group(2))
        if m.group(1) == 'all':
            return all(cfg_eval(a) for a in args)
        if m.group(1) == 'any':
            return any(cfg_eval(a) for a in args)
        return not cfg_eval(args[0])
    m = re.fullmatch(r'(\w+)\s*=\s*"([^"]*)"', expr)
    if m:
        k, v = m.groups()
        if k == 'target_has_atomic':
            return v in HAS_ATOMIC
        if k == 'target_feature':
            return v in TARGET_FEATURES
        return CFG.get(k) == v
    return expr in CFG_FLAGS  # anything else (docsrs, loom, miri, ...) is off


def target_ok(t):
    if t.startswith('cfg('):
        return cfg_eval(t[4:-1])
    return t == config['dearxan']['target']


def manifest(name, version):
    if (name, version) == root_key:
        return root_toml
    return tomllib.load(open(os.path.join(crate_dir, f'{name}-{version}', 'Cargo.toml'), 'rb'))


def deps_of(m):
    """(key, spec) of the normal dependencies that apply to this target."""
    out = list(m.get('dependencies', {}).items())
    for t, sect in m.get('target', {}).items():
        if target_ok(t):
            out += list(sect.get('dependencies', {}).items())
    return out


def dep_version(parent, version, real_name):
    for d in lock_pkgs[(parent, version)].get('dependencies', []):
        parts = d.split(' ')
        if parts[0] == real_name:
            return parts[1] if len(parts) > 1 else by_name[real_name][0]
    raise KeyError(f'{parent} {version} -> {real_name}')


def is_proc_macro(m):
    lib = m.get('lib', {})
    return bool(lib.get('proc-macro') or lib.get('proc_macro'))


root_version = root_toml['package']['version']
if not isinstance(root_version, str):
    root_version = root_toml['workspace']['package']['version']
root_key = (root_toml['package']['name'], root_version)
parents = {}
features = {}  # (name, version) -> enabled features
active = set()
work = [(root_key[0], root_key[1], set(config['dearxan']['features']) | {'default'})]
while work:
    name, version, feats = work.pop()
    key = (name, version)
    have = features.setdefault(key, set())
    new = set(feats) - have
    if key in active and not new:
        continue
    active.add(key)
    have |= new
    m = manifest(name, version)
    if is_proc_macro(m):
        continue  # runs in the compiler only: neither it nor its dependencies reach the library
    fdefs = m.get('features', {})
    changed = True
    while changed:  # features that enable other features of the same crate
        changed = False
        for f in list(have):
            for item in fdefs.get(f, []):
                if '/' not in item and not item.startswith('dep:') and item not in have:
                    have.add(item)
                    changed = True
    deps = deps_of(m)
    keys = {k for k, _ in deps}
    enabled_opt = set()
    dep_feats = {}
    for f in have:
        for item in fdefs.get(f, []):
            if item.startswith('dep:'):
                enabled_opt.add(item[4:])
            elif '/' in item:
                d, df = item.split('/', 1)
                weak = d.endswith('?')
                d = d.rstrip('?')
                if not weak:
                    enabled_opt.add(d)
                dep_feats.setdefault(d, set()).add(df)
        if f in keys:  # an optional dependency is also a feature of its own name
            enabled_opt.add(f)
    for k, spec in deps:
        spec = spec if isinstance(spec, dict) else {'version': spec}
        if spec.get('workspace'):
            base = root_toml['workspace']['dependencies'][k]
            base = base if isinstance(base, dict) else {'version': base}
            merged = dict(base)
            merged['features'] = list(base.get('features', [])) + list(spec.get('features', []))
            if 'optional' in spec:
                merged['optional'] = spec['optional']
            spec = merged
        if spec.get('optional') and k not in enabled_opt:
            continue
        real = spec.get('package', k)
        try:
            v = dep_version(name, version, real)
        except KeyError as e:
            print('not in Cargo.lock, so not built (left out):', e)
            continue
        want = set(spec.get('features', [])) | dep_feats.get(k, set())
        if spec.get('default-features', spec.get('default_features', True)):
            want.add('default')
        parents.setdefault((real, v), set()).add(name)
        work.append((real, v, want))
    features[key] = have


def vkey(v):
    return tuple(int(x) if x.isdigit() else x for x in re.split(r'[.+-]', v))


compiled = []
for n, v in sorted(active, key=lambda k: (k[0], vkey(k[1]))):
    if (n, v) == root_key:
        continue
    m = manifest(n, v)
    pkg = m.get('package', {})
    lic = pkg.get('license') or ('file: ' + pkg.get('license-file', '?'))
    pm = is_proc_macro(m)
    print(f'{n} {v} | {"proc-macro, left out" if pm else "compiled"} | {lic} | from {", ".join(sorted(parents.get((n, v), [])))}')
    if not pm:
        compiled.append({'name': n, 'version': v, 'license': lic, 'from': sorted(parents.get((n, v), []))})
with open(out_json, 'w', encoding='utf-8') as f:
    json.dump(compiled, f, indent=1)
print(f'{len(compiled)} crates compiled into the library -> {out_json}')
