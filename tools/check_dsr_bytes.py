# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
"""Static check of the Remastered port's expected bytes against a copy of DarkSoulsRemastered.exe.

usage: check_dsr_bytes.py EXE SOURCE.cpp [SOURCE.cpp ...]

For every hook-toolkit call it can read in a source file it checks the file's bytes at the RVA:
  detour / detour-like (detour, bytes_match, mid_hook, patch):  the expected-bytes array equals the bytes at the RVA
  redirect_call(site, target):                                   an E8 rel32 at the site that calls the target
  swap_pointer(slot, expect):                                    the 8-byte pointer at the slot equals base + expect
RVAs come from `constexpr uintptr_t kName = 0x...;` lines (and + - * of them), arrays from the nearest preceding
`static const uint8_t name[N] = {...};` in the same file. Arxan-hidden code differs on disk from memory after
dearxan: such sites are marked "runtime check" in the source and may legitimately fail here.
Read-only; never run it on the game folder's own exe (copy it first)."""
import re
import struct
import sys

sys.stdout.reconfigure(encoding='utf-8', errors='replace')


class Pe:
    def __init__(self, path):
        self.d = open(path, 'rb').read()
        pe = struct.unpack_from('<I', self.d, 0x3C)[0]
        nsec = struct.unpack_from('<H', self.d, pe + 6)[0]
        opt = struct.unpack_from('<H', self.d, pe + 20)[0]
        self.base = struct.unpack_from('<Q', self.d, pe + 24 + 24)[0]
        self.secs = []
        for i in range(nsec):
            o = pe + 24 + opt + i * 40
            vsize, va, rsize, roff = struct.unpack_from('<IIII', self.d, o + 8)
            self.secs.append((va, max(vsize, rsize), roff, rsize))

    def read(self, rva, n):
        for va, size, roff, rsize in self.secs:
            if va <= rva < va + size:
                off = rva - va
                if off + n > rsize:
                    return None
                return self.d[roff + off: roff + off + n]
        return None


def parse(src):
    consts = {}
    for m in re.finditer(r'constexpr\s+(?:uintptr_t|uint32_t|int32_t|int)\s+(k\w+)\s*=\s*(0x[0-9A-Fa-f]+|\d+)\s*;', src):
        consts[m.group(1)] = int(m.group(2), 0)
    arrays = []
    for m in re.finditer(r'static\s+const\s+uint8_t\s+(\w+)\s*\[\s*\w*\s*\]\s*=\s*\{([^}]*)\}', src):
        vals = [int(v.strip(), 0) for v in m.group(2).split(',') if v.strip()]
        arrays.append((m.start(), m.group(1), bytes(vals)))
    return consts, arrays


def value(expr, consts):
    """An RVA expression: constants, numbers, + - * (e.g. `kVtable + kSlot * 8`)."""
    expr = expr.strip()
    if not re.fullmatch(r'[\w\s+*-]+', expr):
        return None
    if any(n not in consts for n in re.findall(r'[A-Za-z_]\w*', expr)):
        return None
    try:
        return int(eval(expr, {'__builtins__': {}}, dict(consts)))
    except Exception:
        return None


def check(pe, path):
    src = open(path, encoding='utf-8').read()
    consts, arrays = parse(src)
    bad = ok = 0
    for m in re.finditer(r'\b(detour|bytes_match|mid_hook|patch)\(\s*([^,()]+?)\s*,\s*(\w+)\s*,', src):
        kind, rva_e, arr = m.group(1), m.group(2), m.group(3)
        if arr in ('nullptr', 'expect'):
            continue
        rva = value(rva_e, consts)
        cands = [a for a in arrays if a[1] == arr and a[0] < m.start()]
        line = src.count('\n', 0, m.start()) + 1
        if rva is None or not cands:
            print('%s:%d: %s(%s, %s): cannot resolve' % (path, line, kind, rva_e, arr))
            continue
        want = cands[-1][2]
        have = pe.read(rva, len(want))
        if have == want:
            ok += 1
        else:
            bad += 1
            print('%s:%d: %s at +%X: expected %s, file has %s' % (path, line, kind, rva, want.hex(' '),
                                                                  have.hex(' ') if have else '?'))
    for m in re.finditer(r'\bredirect_call\(\s*([^,()]+?)\s*,\s*([^,()]+?)\s*,', src):
        site, target = value(m.group(1), consts), value(m.group(2), consts)
        line = src.count('\n', 0, m.start()) + 1
        if site is None or target is None:
            print('%s:%d: redirect_call(%s, %s): cannot resolve' % (path, line, m.group(1), m.group(2)))
            continue
        b = pe.read(site, 5)
        if b and b[0] == 0xE8 and site + 5 + struct.unpack('<i', b[1:])[0] == target:
            ok += 1
        else:
            bad += 1
            print('%s:%d: redirect_call at +%X: not a call of +%X (%s)' % (path, line, site, target,
                                                                         b.hex(' ') if b else '?'))
    for m in re.finditer(r'\bswap_pointer\(\s*([^,()]+?)\s*,\s*([^,()]+?)\s*,', src):
        slot, expect = value(m.group(1), consts), value(m.group(2), consts)
        line = src.count('\n', 0, m.start()) + 1
        if slot is None or expect is None:
            print('%s:%d: swap_pointer(%s, %s): cannot resolve' % (path, line, m.group(1), m.group(2)))
            continue
        b = pe.read(slot, 8)
        if b and struct.unpack('<Q', b)[0] == pe.base + expect:
            ok += 1
        else:
            bad += 1
            print('%s:%d: swap_pointer at +%X: does not hold +%X' % (path, line, slot, expect))
    print('%s: %d checked, %d mismatched' % (path, ok + bad, bad))
    return bad


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    pe = Pe(sys.argv[1])
    bad = sum(check(pe, p) for p in sys.argv[2:])
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
