#!/usr/bin/env python3
"""Find glitch frames in an autotest `record` capture (record.raw + record.csv).

usage: find_glitches.py <dir> [--png <out dir>]

Two kinds are reported:
- Smeared cuts: a camera cut should be one jump between two frames. Frames between the two shots that
  belong to neither ("in-between") are glitches.
- Flickers: a run of 1 to 6 frames that differs from the frames on both sides of it while those agree
  with each other, e.g. a character vanishing. Differences are the largest mean over 10x10 px tiles, so
  one character in a corner counts as much as a whole-screen flash.

Needs numpy, and Pillow for --png (contact sheets of each glitch).
"""
import csv, os, sys
import numpy as np

W, H = 430, 180
d = sys.argv[1]
rows = list(csv.DictReader(open(os.path.join(d, 'record.csv'))))
raw = np.memmap(os.path.join(d, 'record.raw'), np.uint8, 'r')
n = len(raw) // (W * H * 4)
raw = raw[:n * W * H * 4].reshape(n, H, W, 4)
rows = rows[:n]

def img(i):
    return raw[i, :, :, :3].astype(np.int16)

t = lambda i: float(rows[i]['t_ms'])

def diff(a, b):
    t = np.abs(a - b).mean(axis=2).reshape(H // 10, 10, W // 10, 10).mean(axis=(1, 3))
    return float(t.max()), float(t.mean())

MAXRUN = 6
step = np.zeros((n, 2))
buf = {}
skip = np.full((n, MAXRUN + 1), 1e9)      # skip[i][k] = tile diff of frame i-1 and i+k
for i in range(n):
    buf[i] = img(i); buf.pop(i - MAXRUN - 2, None)
    if i: step[i] = diff(buf[i - 1], buf[i])
    for k in range(1, MAXRUN + 1):
        if i - k - 1 >= 0: skip[i - k][k] = diff(buf[i - k - 1], buf[i])[0]

def jump(i):
    around = np.r_[step[max(1, i - 15):max(1, i - 8), 1], step[i + 9:i + 16, 1]]
    return step[i][1] > 6 and step[i][1] > 5 * np.median(around)

# Group the jumps: each group is one cut, and everything inside it an in-between frame
cuts, i = [], 1
while i < n - 1:
    if not jump(i):
        i += 1; continue
    j = i
    m = i + 1
    while m < n - 1 and t(m) - t(j) < 40:     # one stock frame, 33 ms, is the longest a smear can last
        if jump(m): j = m
        m += 1
    cuts.append((i, j - i))
    i = j + 1
glitches = []
i = 1
while i < n - MAXRUN - 1:
    hit = 0
    for k in range(1, MAXRUN + 1):
        inn, out, across = step[i][0], step[i + k][0], skip[i][k]
        if min(inn, out) > 10 and across < 0.4 * min(inn, out):
            hit = k; break
    if hit and not any(c <= i + hit and i <= c + m for c, m in cuts if m):
        near = min((abs(c - i) for c, _ in cuts), default=10**9)
        glitches.append((i, hit, step[i][0], step[i + hit][0], skip[i][hit], near))
        i += hit + 1
    else:
        i += 1

near_cut = lambda i: any(abs(t(c) - t(i)) < 100 for c, _ in cuts)
print(f'{n} frames, {(t(n-1)-t(0))/1000:.2f} s, {len(cuts)} cuts, {sum(k > 0 for _, k in cuts)} smeared '
      f'({sum(k for _, k in cuts)} in-between frames), {len(glitches)} flickers '
      f'({sum(near_cut(g[0]) for g in glitches)} within 100 ms of a cut)')
print('cuts (frame+in-between frames@ms):', ' '.join(f'{c}+{k}@{t(c)-t(0):.0f}' for c, k in cuts))
for i, k, a, b, x, near in glitches:
    r = rows[i]
    print(f'  frame {i} len {k} t={t(i)-t(0):.0f} ms in={a:.0f} out={b:.0f} across={x:.0f} '
          f'main={r["main_frame"]} ticks={r["ticks"]} cut_dist={near if near < 1e8 else "-"}')
bars = (np.array(raw[:, 20:160:20, 2:40:8, :3]).reshape(n, -1).max(axis=1) < 8) & \
       (np.array(raw[:, 20:160:20, 392:428:8, :3]).reshape(n, -1).max(axis=1) < 8)
edges = [i for i in range(1, n) if bars[i] != bars[i - 1]]
print('side bars change at:', ' '.join(f'{i}:{int(bars[i])}@{t(i)-t(0):.0f}' for i in edges))

if '--png' in sys.argv:
    from PIL import Image
    out = sys.argv[sys.argv.index('--png') + 1]
    os.makedirs(out, exist_ok=True)
    for i, k in ([(c, m) for c, m in cuts if m] + [g[:2] for g in glitches])[:80]:
        idx = range(max(0, i - 2), min(n, i + k + 2))
        sheet = Image.new('RGB', (W, H * len(idx)))
        for j, f in enumerate(idx):
            sheet.paste(Image.fromarray(np.ascontiguousarray(raw[f, :, :, 2::-1])), (0, H * j))
        sheet.save(os.path.join(out, f'glitch_{i:05d}.png'))
