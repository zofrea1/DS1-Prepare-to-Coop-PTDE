# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds src/dsr/coop/team_died_art.inc: Remastered's death text band lettered "YOUR TEAM DIED" (D22).

PTDE's recipe (tools/build_team_died.py) re-run on Remastered's own atlas. Remastered's English "Menu14"
(menu/ENGLISH/menu_local.tpf.dcx) is PTDE's at twice the size: 2048 x 2048 BC3, 12 levels, the death text "YOU DIED" in
rows 992-1192 (dark red on black, opaque), "TARGET DESTROYED" in rows 1208-1355 and "BLACK PHANTOM DESTROYED" in rows
1576-1715 (crisp white with alpha). Y, O, U, D, I and E are the band's own letters; R, T and A come from TARGET
DESTROYED and M from BLACK PHANTOM DESTROYED, scaled to the band's letters with the scale, blur and gain fitted on the
letters both lines share (D, E, O, Y), as on PTDE. Remastered's letters stand a little apart: the band's split at a
higher threshold, and B and L of BLACK do not touch (so M is the twelfth letter).

The band is a patch (tools/bc3patch.py) that src/dsr/title.cpp keeps beside the game's own band and swaps in while a
team wipe's death text shows (title_death_band, deathtext.cpp).

usage: build_team_died_dsr.py <DARK SOULS REMASTERED folder> [--menu-local FILE] [--preview PNG]
Reads the game's menu/ENGLISH/menu_local.tpf.dcx (never writes it). Needs numpy, scipy and Pillow; then rebuild.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bc3patch  # noqa: E402
from build_team_died import TEXT, columns, crisp, fit, render, rows_of, scaled  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_INC = os.path.join(ROOT, 'src', 'dsr', 'coop', 'team_died_art.inc')
K = 2                                  # Remastered's atlas over PTDE's
BAND = (496 * K, 596 * K)              # rows of the death text
WIDTH = 1024 * K
TARGET = (604 * K, 677 * K + 1)        # TARGET DESTROYED (first and last row)
PHANTOM = (788 * K, 857 * K + 1)       # BLACK PHANTOM DESTROYED


def band_letters(atlas):
    band = atlas[BAND[0]:BAND[1]]
    red = band[:, :, 0]
    assert band[:, :, 3].min() >= 250, 'the death text band is not opaque: another language or version?'
    spans = columns(red, 20)  # the band's E and D touch below 20
    assert len(spans) == 7, spans  # Y O U  D I E D
    return band, red, spans


def build(atlas):
    band, red, spans = band_letters(atlas)
    own = dict(zip('YOUDIED', spans))
    rgb_per_red = np.array([1.0, (band[:, :, 1][red > 30] / red[red > 30]).mean(),
                            (band[:, :, 2][red > 30] / red[red > 30]).mean()])
    target_cols = columns(atlas[TARGET[0]:TARGET[1] + 1, :, 3], 20)
    assert len(target_cols) == 15, target_cols
    target = {'T': target_cols[0], 'A': target_cols[1], 'R': target_cols[2], 'E': target_cols[4],
              'D': target_cols[6], 'O': target_cols[11], 'Y': target_cols[12]}
    phantom_cols = columns(atlas[PHANTOM[0]:PHANTOM[1] + 1, :, 3], 20)
    assert len(phantom_cols) == 21, phantom_cols  # B L A C K  P H A N T O M  D E S T R O Y E D, none touching
    phantom = {'O': phantom_cols[10], 'M': phantom_cols[11], 'D': phantom_cols[12], 'E': phantom_cols[13]}

    def own_letter(ch):
        x0, x1 = own[ch]
        return red[:, x0:x1 + 1]

    def own_ink(ch):
        t = own_letter(ch)
        t0, t1 = rows_of(t, 6)
        return t[t0:t1 + 1]

    target_pairs = [(crisp(atlas, TARGET[0], TARGET[1], *target[ch])[0], own_ink(ch)) for ch in 'DEOY']
    phantom_pairs = [(crisp(atlas, PHANTOM[0], PHANTOM[1], *phantom[ch])[0], own_ink(ch)) for ch in 'DEO']
    fits = {}
    for name, pairs, sx0 in (('target', target_pairs, 1.40), ('phantom', phantom_pairs, 1.70)):
        err, sx, sy, sigma, gain, rms = fit(pairs, np.arange(sx0 - 0.06, sx0 + 0.065, 0.01),
                                            np.arange(1.18, 1.385, 0.01))
        fits[name] = (sx, sy, sigma, gain)
        print('fit %s: across %.2f, up %.2f, blur %.1f, gain %.1f (rms %.1f of 0-%d)' % (name, sx, sy, sigma, gain,
                                                                                         rms, int(red.max())))
    baseline = rows_of(own_letter('D'), 6)[1]

    def made(span, rows, source):
        sx, sy, sigma, gain = fits[source]
        cov, _ = crisp(atlas, rows[0], rows[1], *span)
        c = render(scaled(cov, sx, sy), gain, sigma)
        t0, t1 = rows_of(c, 6)
        c0, c1 = columns(c, 0)[0][0], columns(c, 0)[-1][1]
        return c[t0:t1 + 1, c0:c1 + 1]

    glyphs = {}
    for ch in 'YOUDIE':
        g = own_letter(ch)
        t0, t1 = rows_of(g, 0)
        glyphs[ch] = (g[t0:t1 + 1], t0)
    for ch in 'RTA':
        glyphs[ch] = (made(target[ch], TARGET, 'target'), None)
    glyphs['M'] = (made(phantom['M'], PHANTOM, 'phantom'), None)

    gaps = [own['O'][0] - own['Y'][1] - 1, own['U'][0] - own['O'][1] - 1, own['E'][0] - spans[4][1] - 1]
    letter_gap = int(round(np.mean(gaps)))
    word_gap = spans[3][0] - spans[2][1] - 1
    pieces = []
    for word_i, word in enumerate(TEXT.split(' ')):
        if word_i:
            pieces.append(('gap', word_gap))
        for i, ch in enumerate(word):
            if i:
                pieces.append(('gap', letter_gap))
            pieces.append(('glyph', ch))
    width = sum(v if kind == 'gap' else glyphs[v][0].shape[1] for kind, v in pieces)
    centre = (spans[0][0] + spans[-1][1]) / 2.0
    x = int(round(centre - width / 2.0))
    assert x >= 16 * K and x + width <= WIDTH - 16 * K, ('does not fit', x, width)
    out = np.zeros((BAND[1] - BAND[0], WIDTH))
    for kind, v in pieces:
        if kind == 'gap':
            x += v
            continue
        g, t0 = glyphs[v]
        if t0 is None:
            t0 = baseline - g.shape[0] + 1  # sit on the baseline
        h, w = g.shape
        out[t0:t0 + h, x:x + w] = np.maximum(out[t0:t0 + h, x:x + w], g)
        x += w
    rgba = np.zeros((out.shape[0], WIDTH, 4), np.uint8)
    rgba[:, :, :3] = np.clip(out[:, :, None] * rgb_per_red[None, None, :] + 0.5, 0, 255).astype(np.uint8)
    rgba[:, :, 3] = 255
    print('YOUR TEAM DIED: %d px wide (YOU DIED %d), letter gap %d, word gap %d' % (
        width, spans[-1][1] - spans[0][0] + 1, letter_gap, word_gap))
    return rgba


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('game', nargs='?', help='the DARK SOULS REMASTERED folder')
    ap.add_argument('--menu-local', help='menu/ENGLISH/menu_local.tpf.dcx (default: in the game folder)')
    ap.add_argument('--preview', help='write the band before and after (first level, as the game shows it)')
    a = ap.parse_args()
    path = a.menu_local or os.path.join(a.game, 'menu', 'ENGLISH', 'menu_local.tpf.dcx')
    w, h, levels = bc3patch.dds_levels(bc3patch.tpf_texture(path, 'Menu14'))
    assert (w, h, len(levels)) == (2048, 2048, 12), (w, h, len(levels))
    orig = bc3patch.decode_level(levels[0], w, h, 0)
    band = build(orig.astype(np.float64))
    new0 = orig.copy()
    new0[BAND[0]:BAND[1]] = band
    changed = (new0 != orig).any(-1)
    patch, pics = bc3patch.make_patch('Menu14 (menu/ENGLISH/menu_local)', 'kTeamDied', w, h, levels, new0, changed)
    blocks = sum(n for kind, n in patch['ops'] if kind != bc3patch.KEEP)
    print('Menu14: %d blocks written over %d levels, %d in the pool' % (blocks, len(patch['lv']),
                                                                        len(patch['pool']) // 16))
    header = ('Generated by tools/build_team_died_dsr.py from the game\'s menu_local.tpf.dcx "Menu14": the death text\'s\n'
              'band lettered "YOUR TEAM DIED" from the atlas\'s own letters (D22), as a BC3 block patch\n'
              '(tools/bc3patch.py). src/dsr/title.cpp swaps it in and out at run time (title_death_band).')
    bc3patch.write_inc(OUT_INC, header, [patch])
    print('wrote', OUT_INC)
    if a.preview:
        shown = bc3patch.decode_level(bc3patch.apply_patch(patch, levels)[0], w, h, 0)
        o = orig[BAND[0]:BAND[1], :, :3].astype(np.float64)
        n = shown[BAND[0]:BAND[1], :, :3].astype(np.float64)
        both = np.vstack([o, np.full((8, w, 3), 40.0), n]) * 2.5  # brightened: the band is dark red
        Image.fromarray(np.clip(both, 0, 255).astype(np.uint8)).save(a.preview)
        print('wrote', a.preview)


if __name__ == '__main__':
    main()
