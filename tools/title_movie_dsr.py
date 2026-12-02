# SPDX-License-Identifier: GPL-3.0-or-later
"""The title movie's edition line (D21): the data src/dsr/title.cpp paints into Remastered's title movie as it plays.

Remastered's title screen plays movww/frpg_title.bik (Bink 1, 1920 x 1080, 293 frames, 29.97 fps, grey: every chroma
sample is 128) and then shows the logo texture. Its last frame is that texture at 1:1, moved by (-64, +308) (the
2048-wide texture centred on 1920). From frame 159, "REMASTERED" fades in while it shrinks from about 103 % to its size
and rises about 3 pixels; from frame 242 the picture holds still. No new movie is made (D21: the build needs no
proprietary tools): the game decodes the movie into Y, Cr and Cb planes in memory and uploads them, and title.cpp
paints the edition line into each decoded Y plane before the upload, with REMASTERED's own fade, scale and drift
fitted here frame by frame, so the movie ends on the logo the texture then shows.

Fitted from the game's own files: the texture-to-movie mapping (scale, offset, tone) on the last frame's REMASTERED;
each frame's fade, scale and drift on REMASTERED against that mapping. The line is the patched logo's (build_title_dsr.py),
mapped the same way. The movie is decoded with ffmpeg (on PATH, or imageio-ffmpeg's), which decodes Bink 1 exactly
as binkw64.dll does.
"""
import os
import shutil
import subprocess

import numpy as np
from PIL import Image
from scipy import ndimage, optimize

MOVIE_W, MOVIE_H, MOVIE_FRAMES = 1920, 1080, 293
ROWS = (560, 760)  # the movie rows kept: below DARK SOULS's lowest reach and around REMASTERED


def ffmpeg_exe(given=None):
    if given:
        return given
    exe = shutil.which('ffmpeg')
    if exe:
        return exe
    try:
        import imageio_ffmpeg
        return imageio_ffmpeg.get_ffmpeg_exe()
    except ImportError:
        raise SystemExit('ffmpeg is needed to decode the title movie: put it on PATH, pass --ffmpeg, or '
                         'pip install imageio-ffmpeg')


def read_movie(path, ffmpeg):
    """The movie's Y rows ROWS of every frame (frames x rows x 1920, uint8), and the lowest row DARK SOULS reaches."""
    fs = MOVIE_W * MOVIE_H * 3 // 2
    proc = subprocess.Popen([ffmpeg, '-v', 'error', '-i', path, '-f', 'rawvideo', '-pix_fmt', 'yuv420p', '-'],
                            stdout=subprocess.PIPE)
    frames, lowest = [], 0
    while True:
        buf = proc.stdout.read(fs)
        if len(buf) < fs:
            break
        f = np.frombuffer(buf, np.uint8)
        y = f[:MOVIE_W * MOVIE_H].reshape(MOVIE_H, MOVIE_W)
        uv = f[MOVIE_W * MOVIE_H:]
        assert uv.min() == 128 and uv.max() == 128, 'the title movie has colour: not the movie this was made for'
        logo = np.nonzero((y[:ROWS[0] + 60] > 17).any(1))[0]
        if len(logo):
            lowest = max(lowest, int(logo[-1]))
        frames.append(y[ROWS[0]:ROWS[1]].copy())
    proc.wait()
    assert len(frames) == MOVIE_FRAMES, 'the title movie has %d frames, not %d' % (len(frames), MOVIE_FRAMES)
    return np.stack(frames), lowest


def _sample(src, x0, y0, s, dx, dy, rows, cols):
    """SRC (texture pixels, its corner at X0, Y0) mapped to movie pixels ROWS x COLS: texture point t lands on
    s * t + d. Bilinear, zero outside (as title.cpp samples)."""
    yy, xx = np.meshgrid(rows, cols, indexing='ij')
    u = (xx - dx) / s - x0
    v = (yy - dy) / s - y0
    return ndimage.map_coordinates(src, [v, u], order=1, mode='constant', cval=0.0)


def fit(movie, lowest, tex_lum, cut):
    """The mapping and the per-frame animation. LOWEST: the lowest movie row DARK SOULS reaches; TEX_LUM: the original
    logo texture's brightness (2048 x 512); CUT: its first row under DARK SOULS (where build_title_dsr.py clears for
    the new line)."""
    last = movie[-1].astype(np.float64)
    last[:lowest + 1 - ROWS[0]] = 16  # REMASTERED only
    under = tex_lum.copy()
    under[:cut] = 0
    # REMASTERED's box in the last frame, and a first guess from its ink extents
    ink = last > 16 + 110
    rows = np.nonzero(ink.any(1))[0] + ROWS[0]
    cols = np.nonzero(ink.any(0))[0]
    t_ink = under > 128
    t_rows, t_cols = np.nonzero(t_ink.any(1))[0], np.nonzero(t_ink.any(0))[0]
    s0 = (cols[-1] - cols[0]) / (t_cols[-1] - t_cols[0])
    g = [s0, cols[0] - s0 * t_cols[0], rows[0] - s0 * t_rows[0], 1.0, 1.0]
    box_r = np.arange(rows[0] - 12, rows[-1] + 13)
    box_c = np.arange(cols[0] - 24, cols[-1] + 25)
    target = last[box_r - ROWS[0]][:, box_c]

    def tone(val, gain, gamma):
        return gain * 219 * np.clip(val / 255.0, 0, 1) ** gamma

    def err_map(p):
        s, dx, dy, gain, gamma = p
        if not (0.8 < s < 1.25 and 0.5 < gain < 2.0 and 0.5 < gamma < 2.0):
            return 1e9
        return ((16 + tone(_sample(under, 0, 0, s, dx, dy, box_r, box_c), gain, gamma) - target) ** 2).mean()

    r = optimize.minimize(err_map, g, method='Nelder-Mead', options={'maxiter': 4000, 'xatol': 1e-4, 'fatol': 1e-5})
    s_m, dx_m, dy_m, gain_m, gamma_m = r.x
    mapping = dict(scale=s_m, dx=dx_m, dy=dy_m, gain=gain_m, gamma=gamma_m, rms=float(np.sqrt(r.fun)))
    # REMASTERED frame by frame, backward from the still end: scale about the box's centre, drift, fade
    cx, cy = (box_c[0] + box_c[-1]) / 2.0, (box_r[0] + box_r[-1]) / 2.0
    pre = tone(under, 1.0, gamma_m)  # the tone curve before the sampling (title.cpp samples toned values)
    steps = {}
    prev = [1.0, 0.0, 0.0]
    for f in range(MOVIE_FRAMES - 1, -1, -1):
        y = movie[f].astype(np.float64)[box_r - ROWS[0]][:, box_c] - 16
        if y.max() <= 0.5:
            break  # before REMASTERED appears

        def bad(p):
            return not (0.9 < p[0] < 1.1 and abs(p[1]) < 20 and abs(p[2]) < 20)

        def model(p):
            s, tx, ty = p
            sc = s_m * s
            dx = cx + s * (dx_m - cx) + tx
            dy = cy + s * (dy_m - cy) + ty
            return _sample(pre, 0, 0, sc, dx, dy, box_r, box_c), sc, dx, dy

        def err(p):
            if bad(p):
                return 1e9
            m = model(p)[0]
            a = max(0.0, (m * y).sum() / max((m * m).sum(), 1e-9))
            return ((a * m - y) ** 2).mean()

        r = optimize.minimize(err, prev, method='Nelder-Mead',
                              options={'maxiter': 800, 'xatol': 1e-4, 'fatol': 1e-5,
                                       'initial_simplex': [prev, [prev[0] + 0.002, prev[1], prev[2]],
                                                           [prev[0], prev[1] + 0.3, prev[2]],
                                                           [prev[0], prev[1], prev[2] + 0.3]]})
        prev = list(r.x)
        m, sc, dx, dy = model(r.x)
        a = max(0.0, (m * y).sum() / max((m * m).sum(), 1e-9))
        steps[f] = dict(alpha=a, scale=sc, dx=dx, dy=dy, rms=float(np.sqrt(r.fun)))
    first = min(steps)
    return mapping, [steps[f] for f in range(first, MOVIE_FRAMES)], first


def line_source(shown_lum, cut, gamma):
    """Our line in texture pixels, toned (0..219 before the fade): its box (x0, y0) and values (uint8)."""
    line = shown_lum.copy()
    line[:cut] = 0
    val = 219 * np.clip(line / 255.0, 0, 1) ** gamma
    ys, xs = np.nonzero(val >= 0.5)
    y0, y1, x0, x1 = ys.min() - 2, ys.max() + 3, xs.min() - 2, xs.max() + 3
    return x0, y0, np.clip(np.round(val[y0:y1, x0:x1]), 0, 219).astype(np.uint8)


def paint(src, x0, y0, step, box):
    """One frame's painted box as title.cpp makes it (box: x0, y0, x1, y1 in movie pixels, end exclusive)."""
    rows = np.arange(box[1], box[3])
    cols = np.arange(box[0], box[2])
    v = _sample(src.astype(np.float64), x0, y0, step['scale'], step['dx'], step['dy'], rows, cols)
    return np.clip(np.floor(16 + step['alpha'] * v + 0.5), 16, 235).astype(np.uint8)


def paint_box(movie, first, steps, src, x0, y0, lowest):
    """The movie pixels cleared and painted: wherever REMASTERED reaches from FIRST on, and wherever the line does."""
    reach = (movie[first:] > 16).any(0)
    reach[:lowest + 1 - ROWS[0]] = False  # REMASTERED's reach, not DARK SOULS's
    r, c = np.nonzero(reach)
    bx0, by0, bx1, by1 = c.min(), r.min() + ROWS[0], c.max() + 1, r.max() + 1 + ROWS[0]
    h, w = src.shape
    for st in steps:
        for tx, ty in ((x0, y0), (x0 + w, y0 + h)):
            mx, my = st['scale'] * tx + st['dx'], st['scale'] * ty + st['dy']
            bx0, bx1 = min(bx0, int(np.floor(mx)) - 1), max(bx1, int(np.ceil(mx)) + 2)
            by0, by1 = min(by0, int(np.floor(my)) - 1), max(by1, int(np.ceil(my)) + 2)
    box = (max(0, bx0 - 4), max(by0 - 4, lowest + 1), min(MOVIE_W, bx1 + 4), min(by1 + 4, ROWS[1]))
    assert box[1] > lowest, 'the paint box reaches DARK SOULS'
    return box


def rle(values):
    """Zero runs as 0, n (n 1..255); other values as themselves."""
    out, i, flat = [], 0, values.ravel()
    while i < len(flat):
        if flat[i] == 0:
            n = 1
            while i + n < len(flat) and flat[i + n] == 0 and n < 255:
                n += 1
            out += [0, n]
            i += n
        else:
            out.append(int(flat[i]))
            i += 1
    return bytes(out)


def build(movie_path, ffmpeg, orig_lum, shown_lum, cut, preview=None):
    """C++ lines for title_logo.inc, and what they hold (for checks). ORIG_LUM / SHOWN_LUM: the logo texture's first
    level before and after (brightness); CUT: its first row under DARK SOULS."""
    movie, lowest = read_movie(movie_path, ffmpeg_exe(ffmpeg))
    mapping, steps, first = fit(movie, lowest, orig_lum, cut)
    x0, y0, src = line_source(shown_lum, cut, mapping['gamma'])
    box = paint_box(movie, first, steps, src, x0, y0, lowest)
    worst = max(st['rms'] for st in steps)
    print('title movie: mapping scale %.5f, offset (%.2f, %.2f), gain %.3f, gamma %.3f (rms %.2f of 219); '
          'REMASTERED from frame %d, fitted to rms %.2f at worst; paint box x %d-%d, rows %d-%d (DARK SOULS ends '
          'at row %d); line %d x %d texture pixels' % (
              mapping['scale'], mapping['dx'], mapping['dy'], mapping['gain'], mapping['gamma'], mapping['rms'],
              first, worst, box[0], box[2] - 1, box[1], box[3] - 1, lowest, src.shape[1], src.shape[0]))
    packed = rle(src)
    lines = ['', '// The title movie (D21; tools/title_movie_dsr.py): the edition line title.cpp paints into each decoded',
             '// frame of movww/frpg_title.bik from frame kMovieFirst (BINK FrameNum, 1-based). A movie pixel (x, y) takes',
             '// 16 + alpha * line((x - dx) / scale - kMovieLineX, (y - dy) / scale - kMovieLineY), bilinear, inside',
             '// kMoviePaint; frames after the table take its last step.',
             '#define PTC_TITLE_MOVIE 1',
             'constexpr uint32_t kMovieWidth = %d, kMovieHeight = %d, kMovieFrameCount = %d;' % (
                 MOVIE_W, MOVIE_H, MOVIE_FRAMES),
             'constexpr int kMoviePaint[4] = {%d, %d, %d, %d};  // x0, y0, x1, y1 (end exclusive)' % box,
             'constexpr int kMovieLineX = %d, kMovieLineY = %d, kMovieLineW = %d, kMovieLineH = %d;' % (
                 x0, y0, src.shape[1], src.shape[0]),
             'constexpr uint32_t kMovieFirst = %d;' % (first + 1),
             'const MovieStep kMovieSteps[%d] = {' % len(steps)]
    for st in steps:
        lines.append('    {%.6ff, %.7ff, %.4ff, %.4ff},' % (st['alpha'], st['scale'], st['dx'], st['dy']))
    lines.append('};')
    lines.append('// the line, 0..219 before the fade, row by row; zero runs as 0, count')
    lines.append('const unsigned char kMovieLine[%d] = {' % len(packed))
    for i in range(0, len(packed), 24):
        lines.append('    ' + ', '.join(str(b) for b in packed[i:i + 24]) + ',')
    lines.append('};')
    if preview:
        shots = [first + 4, first + 24, first + 44, first + 64, MOVIE_FRAMES - 1]
        tiles = []
        for f in shots:
            st = steps[min(f - first, len(steps) - 1)]
            ours = movie[f].copy()
            ours[box[1] - ROWS[0]:box[3] - ROWS[0], box[0]:box[2]] = paint(src, x0, y0, st, box)
            tiles.append(np.concatenate([movie[f], np.full((6, MOVIE_W), 60, np.uint8), ours]))
            tiles.append(np.full((14, MOVIE_W), 90, np.uint8))
        Image.fromarray(np.concatenate(tiles)[:, 300:1620]).save(preview)
        print('wrote', preview)
    return lines, dict(box=box, first=first, steps=steps, x0=x0, y0=y0, src=src)
