# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared by the Remastered art tools (build_title_dsr.py, build_icons_dsr.py, build_team_died_dsr.py).

Remastered has no D3DX, so the art goes into the game's textures as BC3 (DXT5) blocks encoded here, laid over the
texture by src/dsr/title.cpp as the game creates it (ID3D11Device::CreateTexture2D). This module reads Remastered's
menu textures (DCX-compressed TPF files of DDS textures), decodes and encodes BC3, makes the smaller mip levels of a
changed picture, and writes the changes as a block patch into a .inc file.

A patch knows its texture by size, level count and a hash of the first level's blocks (FNV-1a 64 over 8-byte words,
fnv1a64_words). Per mip level it covers a rectangle of 4 x 4 blocks and lists ops over the rectangle's blocks in row
order (title.cpp's TexturePatch):
  KEEP n   the next n blocks stay as the game made them
  COPY n   the next n blocks come from the patch's block pool, in order
  FILL n   the pool's next block, n times
Only blocks whose pixels change are written; the rest keep the game's own data. Needs numpy (and Pillow in the tools).
"""
import struct
import zlib

import numpy as np

KEEP, COPY, FILL = 0, 1, 2


# ---------------------------------------------------------------- the game's files
def undcx(blob):
    if blob[:4] != b'DCX\x00':
        return blob
    i = blob.find(b'DCA\x00')
    return zlib.decompress(blob[i + struct.unpack_from('>I', blob, i + 4)[0]:])


def tpf_texture(path, name):
    """The DDS file of texture NAME in the (DCX-compressed) TPF at PATH."""
    tpf = undcx(open(path, 'rb').read())
    assert tpf[:4] == b'TPF\x00', path
    count = struct.unpack_from('<I', tpf, 8)[0]
    wide = tpf[0xE] == 1
    for k in range(count):
        off, size, _f, _t, _m, _fl, name_off, _u = struct.unpack_from('<IIBBBBII', tpf, 0x10 + k * 0x14)
        if wide:
            end = name_off
            while tpf[end:end + 2] != b'\x00\x00':
                end += 2
            have = tpf[name_off:end].decode('utf-16le')
        else:
            have = tpf[name_off:tpf.index(b'\x00', name_off)].decode('shift-jis', 'replace')
        if have == name:
            return tpf[off:off + size]
    raise SystemExit('%s: no texture %s' % (path, name))


def level_size(w, h, k):
    return max(1, w >> k), max(1, h >> k)


def level_bytes(w, h, k):
    lw, lh = level_size(w, h, k)
    return ((lw + 3) // 4) * ((lh + 3) // 4) * 16


def dds_levels(dds):
    """(width, height, [each level's BC3 blocks]) of a DXT5 DDS file."""
    assert dds[:4] == b'DDS ' and dds[84:88] == b'DXT5', 'not a DXT5 DDS texture'
    h, w = struct.unpack_from('<II', dds, 12)
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    out, at = [], 128
    for k in range(mips):
        n = level_bytes(w, h, k)
        out.append(dds[at:at + n])
        at += n
    assert at <= len(dds), 'DDS shorter than its levels'
    return w, h, out


def fnv1a64_words(data):
    """title.cpp's texture hash: FNV-1a 64 over the little-endian 8-byte words of a level's blocks."""
    h = 0xCBF29CE484222325
    for wd in np.frombuffer(data, '<u8').tolist():
        h = ((h ^ wd) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


# ---------------------------------------------------------------- BC3
def _expand565(q):
    q = q.astype(np.int64)
    r, g, b = (q >> 11) & 31, (q >> 5) & 63, q & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.float64)


def _quant565(c):
    c = np.clip(c, 0, 255)
    r = np.rint(c[..., 0] * 31 / 255).astype(np.int64)
    g = np.rint(c[..., 1] * 63 / 255).astype(np.int64)
    b = np.rint(c[..., 2] * 31 / 255).astype(np.int64)
    return (r << 11) | (g << 5) | b


def _alpha_palette(a0, a1):
    pal = np.zeros(a0.shape + (8,), np.int64)
    pal[..., 0], pal[..., 1] = a0, a1
    eight = a0 > a1
    for i in range(1, 7):
        pal[..., 1 + i] = np.where(eight, ((7 - i) * a0 + i * a1) // 7, 0)
    for i in range(1, 5):
        pal[..., 1 + i] = np.where(eight, pal[..., 1 + i], ((5 - i) * a0 + i * a1) // 5)
    pal[..., 6] = np.where(eight, pal[..., 6], 0)
    pal[..., 7] = np.where(eight, pal[..., 7], 255)
    return pal


def decode_blocks(b):
    """(N, 16) BC3 blocks -> (N, 16, 4) RGBA pixels (row order). BC3's colour is always in four-colour mode."""
    b = b.astype(np.int64)
    pal_a = _alpha_palette(b[:, 0], b[:, 1])
    abits = np.zeros(len(b), np.int64)
    for i in range(6):
        abits |= b[:, 2 + i] << (8 * i)
    aidx = (abits[:, None] >> (3 * np.arange(16))) & 7
    alpha = np.take_along_axis(pal_a, aidx, 1)
    c0 = _expand565(b[:, 8] | (b[:, 9] << 8))
    c1 = _expand565(b[:, 10] | (b[:, 11] << 8))
    pal = np.stack([c0, c1, (2 * c0 + c1) // 3, (c0 + 2 * c1) // 3], 1)  # N, 4, 3
    cbits = b[:, 12] | (b[:, 13] << 8) | (b[:, 14] << 16) | (b[:, 15] << 24)
    cidx = (cbits[:, None] >> (2 * np.arange(16))) & 3
    rgb = np.take_along_axis(pal, cidx[..., None].repeat(3, -1), 1)
    return np.concatenate([rgb, alpha[..., None]], -1).astype(np.uint8)


def encode_blocks(px):
    """(N, 16, 4) RGBA pixels -> (N, 16) BC3 blocks: alpha in eight-value mode between the block's extremes, colour
    along its principal axis with two least-squares refinements (weighted by alpha), endpoints ordered c0 > c1."""
    n = len(px)
    out = np.zeros((n, 16), np.uint8)
    a = px[:, :, 3].astype(np.int64)
    a0, a1 = a.max(1), a.min(1)
    pal_a = _alpha_palette(a0, a1)
    aidx = np.abs(a[:, :, None] - pal_a[:, None, :]).argmin(2).astype(np.int64)
    abits = (aidx << (3 * np.arange(16))).sum(1)
    out[:, 0], out[:, 1] = a0, a1
    for i in range(6):
        out[:, 2 + i] = (abits >> (8 * i)) & 0xFF

    rgb = px[:, :, :3].astype(np.float64)
    w = px[:, :, 3] / 255.0 * 0.95 + 0.05
    mean = (rgb * w[..., None]).sum(1) / w.sum(1)[:, None]
    x = rgb - mean[:, None, :]
    cov = np.einsum('nki,nkj,nk->nij', x, x, w)
    v = np.ones((n, 3)) / np.sqrt(3)
    for _ in range(8):
        v2 = np.einsum('nij,nj->ni', cov, v)
        nrm = np.linalg.norm(v2, axis=1)
        v = np.where(nrm[:, None] > 1e-9, v2 / np.maximum(nrm, 1e-12)[:, None], v)
    t = np.einsum('nki,ni->nk', x, v)
    e0 = np.clip(mean + t.max(1)[:, None] * v, 0, 255)
    e1 = np.clip(mean + t.min(1)[:, None] * v, 0, 255)
    wa = np.array([1.0, 0.0, 2 / 3, 1 / 3])
    best_err = np.full(n, np.inf)
    best_q0 = np.zeros(n, np.int64)
    best_q1 = np.zeros(n, np.int64)
    best_idx = np.zeros((n, 16), np.int64)
    for _ in range(3):
        q0, q1 = _quant565(e0), _quant565(e1)
        c0, c1 = _expand565(q0), _expand565(q1)
        pal = np.stack([c0, c1, (2 * c0 + c1) / 3, (c0 + 2 * c1) / 3], 1)
        d = ((rgb[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)
        idx = d.argmin(2)
        err = (np.take_along_axis(d, idx[..., None], 2)[..., 0] * w).sum(1)
        better = err < best_err
        best_err = np.where(better, err, best_err)
        best_q0 = np.where(better, q0, best_q0)
        best_q1 = np.where(better, q1, best_q1)
        best_idx = np.where(better[:, None], idx, best_idx)
        # least squares: x ~ al * e0 + (1 - al) * e1 over the chosen indices
        al = wa[idx]
        be = 1 - al
        aa, ab, bb = (w * al * al).sum(1), (w * al * be).sum(1), (w * be * be).sum(1)
        ax = (w[..., None] * al[..., None] * rgb).sum(1)
        bx = (w[..., None] * be[..., None] * rgb).sum(1)
        det = aa * bb - ab * ab
        ok = np.abs(det) > 1e-9
        sd = np.where(ok, det, 1.0)[:, None]
        n0 = (ax * bb[:, None] - bx * ab[:, None]) / sd
        n1 = (bx * aa[:, None] - ax * ab[:, None]) / sd
        e0 = np.where(ok[:, None], np.clip(n0, 0, 255), e0)
        e1 = np.where(ok[:, None], np.clip(n1, 0, 255), e1)
    q0, q1, idx = best_q0, best_q1, best_idx
    swap = q0 < q1
    q0, q1 = np.where(swap, q1, q0), np.where(swap, q0, q1)
    idx = np.where(swap[:, None], np.array([1, 0, 3, 2])[idx], idx)
    idx = np.where((q0 == q1)[:, None], 0, idx)
    out[:, 8], out[:, 9] = q0 & 0xFF, q0 >> 8
    out[:, 10], out[:, 11] = q1 & 0xFF, q1 >> 8
    cbits = (idx << (2 * np.arange(16))).sum(1)
    for i in range(4):
        out[:, 12 + i] = (cbits >> (8 * i)) & 0xFF
    return out


def to_blocks(img):
    """(H, W, 4) with H, W multiples of 4 -> (H/4, W/4, 16, 4)."""
    h, w = img.shape[:2]
    return img.reshape(h // 4, 4, w // 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(h // 4, w // 4, 16, 4)


def from_blocks(blk):
    bh, bw = blk.shape[:2]
    return blk.reshape(bh, bw, 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(bh * 4, bw * 4, 4)


def pad4(img):
    """Edge-replicated to whole blocks."""
    h, w = img.shape[:2]
    return np.pad(img, ((0, (-h) % 4), (0, (-w) % 4), (0, 0)), mode='edge')


def decode_level(data, w, h, k):
    lw, lh = level_size(w, h, k)
    bw, bh = (lw + 3) // 4, (lh + 3) // 4
    blk = np.frombuffer(data, np.uint8)[:bw * bh * 16].reshape(bw * bh, 16)
    return from_blocks(decode_blocks(blk).reshape(bh, bw, 16, 4))[:lh, :lw]


def _half(img):
    if img.shape[0] > 1:
        img = (img[0::2] + img[1::2]) / 2
    if img.shape[1] > 1:
        img = (img[:, 0::2] + img[:, 1::2]) / 2
    return img


def box_down(img):
    """Half size (2 x 2 box, colour weighted by alpha: straight-alpha art keeps its edges); an axis already at 1
    stays."""
    img = img.astype(np.float64)
    a = img[..., 3:4]
    pm = _half(np.concatenate([img[..., :3] * a, a], -1))
    plain = _half(img)
    a2 = pm[..., 3:4]
    rgb = np.where(a2 > 1e-6, pm[..., :3] / np.maximum(a2, 1e-6), plain[..., :3])
    return np.concatenate([rgb, a2], -1)


def any_down(mask):
    if mask.shape[0] > 1:
        mask = mask[0::2] | mask[1::2]
    if mask.shape[1] > 1:
        mask = mask[:, 0::2] | mask[:, 1::2]
    return mask


# ---------------------------------------------------------------- patches
# The game's smaller levels were made with a wider filter than 2 x 2 (from bigger art): what a change replaces spreads
# this many pixels further at each smaller level.
MIP_MARGIN = 3


def dilate(mask, r):
    """MASK grown by R pixels (a square)."""
    h, w = mask.shape
    p = np.pad(mask, r)
    out = np.zeros_like(mask)
    for dy in range(2 * r + 1):
        for dx in range(2 * r + 1):
            out |= p[dy:dy + h, dx:dx + w]
    return out


def make_patch(name, cname, w, h, levels, new0, changed0, margin=MIP_MARGIN):
    """The patch that turns a texture (its levels' original blocks) into one whose first level is NEW0 (H, W, 4 uint8)
    where CHANGED0 (H, W bool) is set. Each smaller level takes the 2 x 2 average of the level above in the changed
    area (grown by MARGIN pixels a level) and keeps the game's own pixels elsewhere. Returns the patch and the new levels' decoded
    pictures."""
    lv, ops_all, pool_all, pics = [], [], [], []
    prev, prev_ch = None, None
    for k, data in enumerate(levels):
        lw, lh = level_size(w, h, k)
        orig = decode_level(data, w, h, k).astype(np.float64)
        if k == 0:
            pic, ch = new0.astype(np.float64), changed0
        else:
            ch = dilate(any_down(prev_ch), margin)
            pic = np.where(ch[..., None], box_down(prev), orig)
        prev, prev_ch = pic, ch
        bw, bh = (lw + 3) // 4, (lh + 3) // 4
        chp = np.pad(ch, ((0, bh * 4 - lh), (0, bw * 4 - lw)))
        blk_ch = chp.reshape(bh, 4, bw, 4).any(3).any(1)
        orig_blocks = np.frombuffer(data, np.uint8)[:bw * bh * 16].reshape(bh, bw, 16)
        newb = np.array(orig_blocks)
        ys, xs = np.nonzero(blk_ch)
        if len(ys):
            px = to_blocks(pad4(np.clip(np.rint(pic), 0, 255).astype(np.uint8)))
            newb[ys, xs] = encode_blocks(px[ys, xs])
        same = (newb == orig_blocks).all(2)
        todo = blk_ch & ~same
        pics.append(from_blocks(decode_blocks(newb.reshape(-1, 16)).reshape(bh, bw, 16, 4))[:lh, :lw])
        if not todo.any():
            continue
        ys, xs = np.nonzero(todo)
        y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1
        items = [None if not todo[y, x] else newb[y, x].tobytes() for y in range(y0, y1) for x in range(x0, x1)]
        ops, pool = [], []
        i = 0
        while i < len(items):
            if items[i] is None:
                j = i
                while j < len(items) and items[j] is None:
                    j += 1
                ops.append((KEEP, j - i))
                i = j
                continue
            j = i
            while j < len(items) and items[j] == items[i]:
                j += 1
            if j - i >= 2:
                ops.append((FILL, j - i))
                pool.append(items[i])
                i = j
                continue
            j = i
            while j < len(items) and items[j] is not None and not (j + 1 < len(items) and items[j + 1] == items[j]):
                pool.append(items[j])
                j += 1
            if j == i:  # a run of two starts here: let the FILL branch take it
                pool.append(items[j])
                j += 1
            ops.append((COPY, j - i))
            i = j
        lv.append((k, int(x0), int(y0), int(x1 - x0), int(y1 - y0), len(ops_all), len(ops), len(pool_all)))
        ops_all += ops
        pool_all += pool
    patch = dict(name=name, cname=cname, width=w, height=h, levels=len(levels), hash=fnv1a64_words(levels[0]),
                 lv=lv, ops=ops_all, pool=b''.join(pool_all))
    return patch, pics


def apply_patch(patch, levels):
    """The levels with the patch laid over them (what title.cpp does), to check a patch."""
    out = []
    for k, data in enumerate(levels):
        lw, lh = level_size(patch['width'], patch['height'], k)
        bw = (lw + 3) // 4
        buf = bytearray(data)
        for (lk, bx, by, rw, rh, first_op, n_ops, first_block) in patch['lv']:
            if lk != k:
                continue
            pos, blk = 0, first_block
            for kind, n in patch['ops'][first_op:first_op + n_ops]:
                for _ in range(n):
                    x, y = bx + pos % rw, by + pos // rw
                    at = (y * bw + x) * 16
                    if kind == COPY:
                        buf[at:at + 16] = patch['pool'][(blk) * 16:(blk + 1) * 16]
                        blk += 1
                    elif kind == FILL:
                        buf[at:at + 16] = patch['pool'][blk * 16:(blk + 1) * 16]
                    pos += 1
                if kind == FILL:
                    blk += 1
            assert pos == rw * rh
        out.append(bytes(buf))
    return out


def _hex_lines(data, per_line=24):
    return ['    ' + ', '.join('0x%02X' % b for b in data[i:i + per_line]) + ',' for i in range(0, len(data), per_line)]


def write_inc(path, header, patches, list_name=None, extra=()):
    """PATCHES as C++ data for title.cpp (TexturePatch / TexturePatchLevel are defined there), then the lines EXTRA."""
    lines = ['// ' + l if l else '//' for l in header.splitlines()] + ['// Do not edit.']
    for p in patches:
        c = p['cname']
        lines.append('const TexturePatchLevel %sLevels[%d] = {' % (c, max(1, len(p['lv']))))
        for e in p['lv'] or [(0, 0, 0, 0, 0, 0, 0, 0)]:
            lines.append('    {%d, %d, %d, %d, %d, %d, %d, %d},' % e)
        lines.append('};')
        ops = [(kind << 30) | n for kind, n in p['ops']] or [0]
        lines.append('const uint32_t %sOps[%d] = {' % (c, len(ops)))
        for i in range(0, len(ops), 8):
            lines.append('    ' + ', '.join('0x%08X' % o for o in ops[i:i + 8]) + ',')
        lines.append('};')
        pool = p['pool'] or b'\0'
        lines.append('const unsigned char %sBlocks[%d] = {' % (c, len(pool)))
        lines += _hex_lines(pool)
        lines.append('};')
        lines.append('const TexturePatch %s = {"%s", %d, %d, %d, 0x%016XULL, %sLevels, %d, %sOps, %sBlocks};' % (
            c, p['name'], p['width'], p['height'], p['levels'], p['hash'], c, len(p['lv']), c, c))
    if list_name:
        lines.append('const TexturePatch* const %s[%d] = {%s};' % (list_name, len(patches),
                                                                  ', '.join('&' + p['cname'] for p in patches)))
    lines += list(extra)
    open(path, 'w', newline='\n').write('\n'.join(lines) + '\n')
