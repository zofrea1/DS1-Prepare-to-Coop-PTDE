# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds Remastered's title logo with "PREPARE TO CO-OP EDITION" in place of "REMASTERED" (D20).

Remastered's logo is the texture "Title": 2048 x 512 BC3, 12 levels, in menu/ENGLISH/menu_local.tpf.dcx, white
"DARK SOULS" over grey spaced capitals "REMASTERED" on black (opaque). menu/menu_0.tpf.dcx has a 2048 x 640 one-level
variant that also reads "NETWORK TEST VER." under it; both are replaced, as PTDE replaced both of its logos.

The letters are PTDE's own: the two edition lines of assets/PrepareToCoop-Title.png ("PREPARE TO" / "CO-OP EDITION",
lettered from PTDE's logo), set on one line with PTDE's word space, as PTDE's title screen shows them, scaled to span
"DARK SOULS" from the D's left edge to the S's right edge, and centred on the line "REMASTERED" took. Their brightness
and tint are measured on "REMASTERED" (its letters' brightness distribution, matched quantile by quantile), so the
line reads in Remastered's grey instead of PTDE's warm white. "REMASTERED" (and the network test line) is cleared to
the black around it. The enlarged letters read heavier than Remastered's, so their coverage takes the gamma that
gives REMASTERED's stroke weight (stroke width over cap height; fitted on menu_local, used for both).

Every language's menu_local has this same Title picture, so the patch reaches every language. The title movie
(movww/frpg_title.bik), which ends on this logo, gets the same line painted in as it plays (D21,
tools/title_movie_dsr.py).

usage: build_title_dsr.py <DARK SOULS REMASTERED folder> [--menu-local FILE] [--menu-0 FILE] [--movie FILE]
                          [--ffmpeg EXE] [--preview PNG] [--movie-preview PNG] [--even-gaps] [--inc FILE]
Reads the game's files (never writes them). Writes src/dsr/title_logo.inc (the patches src/dsr/title.cpp lays over the
two textures as the game creates them, and the movie's line); rebuild afterwards. --preview writes the new logo as the
game will show it (the patched first level, decoded), over the old one; --movie-preview frames of the movie. Needs
numpy, scipy, Pillow and ffmpeg (or imageio-ffmpeg).
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bc3patch  # noqa: E402
import title_movie_dsr  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PTDE_LOGO = os.path.join(ROOT, 'assets', 'PrepareToCoop-Title.png')
OUT_INC = os.path.join(ROOT, 'src', 'dsr', 'title_logo.inc')
# PTDE's logo (512 x 512): the edition lines lie in this box, right of the third strip's "S" (x < 160).
PTDE_BOX = (160, 330, 512, 450)


def lum(rgb):
    rgb = rgb.astype(np.float64)
    return 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]


def runs(on):
    out, start = [], None
    for i, c in enumerate(on):
        if c and start is None:
            start = i
        if not c and start is not None:
            out.append((start, i - 1))
            start = None
    if start is not None:
        out.append((start, len(on) - 1))
    return out


# ---------------------------------------------------------------- PTDE's edition line
def edition_line(even_gaps=False):
    """PTDE's two edition lines set as one: intensity 0..1, and the word space used (pixels of PTDE's logo). EVEN_GAPS:
    the space between "CO-OP" and "EDITION" (narrower in PTDE's art) widened to the one between "PREPARE" and "TO"."""
    img = np.asarray(Image.open(PTDE_LOGO).convert('RGB'))
    x0, y0, x1, y1 = PTDE_BOX
    box = lum(img[y0:y1, x0:x1]) / 255.0
    lines = [r for r in runs(box.max(1) > 60 / 255.0) if r[1] - r[0] >= 10]
    assert len(lines) == 2, 'PTDE edition lines not found: %r' % lines
    crops = []
    for top, bottom in lines:
        band = box[max(0, top - 2):bottom + 3]
        cols = runs(band.max(0) > 30 / 255.0)
        crops.append((band[:, cols[0][0]:cols[-1][1] + 1], cols))
    # the space between "PREPARE" and "TO": line one's widest gap between letters
    cols = crops[0][1]
    gap = max(b[0] - a[1] - 1 for a, b in zip(cols, cols[1:]))
    if even_gaps:
        c2, cols2 = crops[1]
        a, b = max(zip(cols2, cols2[1:]), key=lambda ab: ab[1][0] - ab[0][1])  # line two's word space
        x0 = cols2[0][0]
        c2 = np.concatenate([c2[:, :a[1] + 1 - x0], np.zeros((c2.shape[0], gap)), c2[:, b[0] - x0:]], 1)
        crops[1] = (c2, cols2)
    h = max(c.shape[0] for c, _ in crops)
    parts = [np.pad(c, ((0, h - c.shape[0]), (0, 0))) for c, _ in crops]
    line = np.concatenate([parts[0], np.zeros((h, gap)), parts[1]], 1)
    return line, gap


# ---------------------------------------------------------------- Remastered's logo
def measure(rgb):
    """DARK SOULS's ink columns and the rows and letters of the line under it ("REMASTERED")."""
    l = lum(rgb)
    rows = runs((l > 40).any(1))
    main = max(rows, key=lambda r: r[1] - r[0])
    under = [r for r in rows if r[0] > main[1] and r[1] - r[0] >= 20][0]
    tall = (l[main[0]:main[1] + 1] > 80).sum(0) >= 25  # letter strokes, not the thin flare or its glints
    cols = np.nonzero(tall)[0]
    return dict(left=int(cols.min()), right=int(cols.max()), logo_bottom=main[1], line=under)


def line_tone(rgb, line):
    """REMASTERED's letters: their brightness quantiles (ink core) and mean tint."""
    l = lum(rgb[line[0]:line[1] + 1])
    core = l > 0.45 * np.percentile(l[l > 20], 99)
    vals = np.sort(l[core])
    tint = rgb[line[0]:line[1] + 1][core].astype(np.float64).mean(0) / vals.mean()
    return vals, tint


def stroke_weight(l):
    """Stroke width over cap height of a line of capitals (L: its brightness): the mean width of the ink runs across
    the middle of the capitals (30 to 70 % of their height, at half the line's bright level)."""
    ink = np.nonzero((l > 40).any(1))[0]
    top, cap = ink[0], ink[-1] - ink[0] + 1
    thr = 0.5 * np.percentile(l[l > 20], 95)
    widths = [b - a + 1 for f in np.linspace(0.3, 0.7, 9) for a, b in runs(l[int(top + f * cap)] > thr)]
    return float(np.mean(widths)) / cap


def toned(intensity, target_vals, tint):
    """Intensity 0..1 to RGB with the target letters' brightness distribution (quantile matched in the ink core,
    linear below it) and tint."""
    v = intensity * 255.0
    core = v > 0.45 * np.percentile(v[v > 20], 99)
    ours = np.sort(v[core])
    q = np.linspace(0, 1, 101)
    xo, xt = np.quantile(ours, q), np.quantile(target_vals, q)
    thr_o, thr_t = 0.45 * np.percentile(v[v > 20], 99), xt[0] * (0.45 * np.percentile(v[v > 20], 99)) / xo[0]
    xp = np.concatenate([[0.0, thr_o], xo[1:]])
    fp = np.concatenate([[0.0, min(thr_t, xt[0])], xt[1:]])
    xp, keep = np.unique(xp, return_index=True)
    fp = np.maximum.accumulate(fp[keep])
    out = np.interp(v, xp, fp, right=fp[-1])
    return np.clip(out[..., None] * tint[None, None, :], 0, 255)


def rebuild(rgba, line_int, gap, gamma=None):
    """The logo with the edition line in place of the line under DARK SOULS (GAMMA: the stroke weight's, fitted when
    None). Returns (new RGBA, gamma, report)."""
    rgb = rgba[..., :3]
    m = measure(rgb)
    vals, tint = line_tone(rgb, m['line'])
    width = m['right'] - m['left'] + 1
    s = width / line_int.shape[1]
    h = max(1, round(line_int.shape[0] * s))
    big = Image.fromarray(line_int.astype(np.float32), mode='F').resize((width, h), Image.LANCZOS)
    big = np.clip(np.asarray(big, np.float64), 0, 1)
    # Lanczos softens a 2x enlargement: an unsharp mask of the enlargement's own scale brings the strokes back
    big = np.clip(big + 0.6 * (big - ndimage.gaussian_filter(big, 0.6 * s)), 0, 1)
    # PTDE's small letters enlarged read heavier than REMASTERED's: the coverage's gamma that gives REMASTERED's
    # stroke weight (stroke width over cap height, measured on both)
    want = stroke_weight(lum(rgb[m['line'][0] - 4:m['line'][1] + 5]))
    if gamma is None:
        gamma = min(np.arange(1.0, 2.51, 0.05),
                    key=lambda g: abs(stroke_weight(lum(toned(big ** g, vals, tint))) - want))
    big = big ** gamma
    col = toned(big, vals, tint)
    out = rgba.copy()
    clear_from = max(m['logo_bottom'] + 1, m['line'][0] - 12)
    out[clear_from:, :, :3] = 0
    out[clear_from:, :, 3] = 255
    ink = np.nonzero((big > 0.02).any(1))[0]
    centre = (m['line'][0] + m['line'][1]) / 2
    top = int(round(centre - (ink[0] + ink[-1]) / 2))
    assert top >= clear_from and top + h <= out.shape[0], 'the line does not fit where REMASTERED was'
    region = out[top:top + h, m['left']:m['left'] + width, :3].astype(np.float64)
    out[top:top + h, m['left']:m['left'] + width, :3] = np.clip(np.maximum(region, col), 0, 255).astype(np.uint8)
    report = ('DARK SOULS x %d-%d, line rows %d-%d -> scale %.3f (PTDE word space %d px), stroke weight %.3f '
              '(gamma %.2f), edition line rows %d-%d, cleared from row %d'
              % (m['left'], m['right'], m['line'][0], m['line'][1], s, gap, want, gamma, top + ink[0], top + ink[-1],
                 clear_from))
    return out, gamma, report


def build(path, name, cname, label, line_int, gap, gamma=None):
    w, h, levels = bc3patch.dds_levels(bc3patch.tpf_texture(path, 'Title'))
    orig = bc3patch.decode_level(levels[0], w, h, 0)
    new0, gamma, report = rebuild(orig, line_int, gap, gamma)
    changed = (new0 != orig).any(-1)
    patch, _ = bc3patch.make_patch(label, cname, w, h, levels, new0, changed)
    patched = bc3patch.apply_patch(patch, levels)
    shown = bc3patch.decode_level(patched[0], w, h, 0)
    blocks = sum(n for kind, n in patch['ops'] if kind != bc3patch.KEEP)
    print('%s: %dx%d, %d levels; %s; %d blocks written, %d in the pool' % (name, w, h, len(levels), report, blocks,
                                                                           len(patch['pool']) // 16))
    return patch, orig, shown, gamma


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('game', nargs='?', help='the DARK SOULS REMASTERED folder')
    ap.add_argument('--menu-local', help='menu/ENGLISH/menu_local.tpf.dcx (default: in the game folder)')
    ap.add_argument('--menu-0', help='menu/menu_0.tpf.dcx (default: in the game folder)')
    ap.add_argument('--preview', help='write the new logo (as the game shows it) over the old one to this PNG')
    ap.add_argument('--even-gaps', action='store_true',
                    help="the three word spaces alike (PTDE's art sets CO-OP EDITION closer than PREPARE TO)")
    ap.add_argument('--inc', default=OUT_INC, help='where the patches go (default src/dsr/title_logo.inc)')
    ap.add_argument('--movie', help='movww/frpg_title.bik (default: in the game folder)')
    ap.add_argument('--ffmpeg', help='ffmpeg to decode the movie with (default: on PATH, else imageio-ffmpeg\'s)')
    ap.add_argument('--movie-preview', help='write frames of the title movie before and after to this PNG')
    a = ap.parse_args()
    local = a.menu_local or os.path.join(a.game, 'menu', 'ENGLISH', 'menu_local.tpf.dcx')
    menu0 = a.menu_0 or os.path.join(a.game, 'menu', 'menu_0.tpf.dcx')
    movie = a.movie or os.path.join(a.game, 'movww', 'frpg_title.bik')
    line_int, gap = edition_line(a.even_gaps)
    p1, orig, shown, gamma = build(local, 'menu_local Title', 'kTitleLocal', 'Title (menu/ENGLISH/menu_local)',
                                   line_int, gap)
    # the variant takes the same letters (its "REMASTERED" is drawn a little thinner)
    p2, _, _, _ = build(menu0, 'menu_0 Title', 'kTitleMenu0', 'Title (menu/menu_0, NETWORK TEST VER.)', line_int, gap,
                        gamma)
    # the title movie ends on the menu_local logo: the same line goes into it (D21)
    m = measure(orig[..., :3])
    cut = max(m['logo_bottom'] + 1, m['line'][0] - 12)
    movie_lines, _ = title_movie_dsr.build(movie, a.ffmpeg, orig[..., :3].max(-1).astype(np.float64),
                                           shown[..., :3].max(-1).astype(np.float64), cut, a.movie_preview)
    header = ('Generated by tools/build_title_dsr.py from the game\'s menu_local.tpf.dcx and menu_0.tpf.dcx "Title",\n'
              'movww/frpg_title.bik and assets/PrepareToCoop-Title.png (PTDE\'s edition letters): "PREPARE TO CO-OP\n'
              'EDITION" in place of "REMASTERED" (D20), as BC3 block patches (tools/bc3patch.py), and in the title\n'
              'movie (D21, tools/title_movie_dsr.py); used by src/dsr/title.cpp.')
    bc3patch.write_inc(a.inc, header, [p1, p2], extra=movie_lines)
    print('wrote', a.inc)
    if a.preview:
        pic = np.concatenate([orig, np.full((16, orig.shape[1], 4), [40, 40, 48, 255], np.uint8), shown])
        Image.fromarray(pic[..., :3]).save(a.preview)
        print('wrote', a.preview)


if __name__ == '__main__':
    main()
