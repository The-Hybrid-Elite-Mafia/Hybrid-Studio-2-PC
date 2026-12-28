#!/usr/bin/env python3
"""Cuts Steven's knob pictures into moving layers, so the pointer can turn and the light ring can follow the value.

original/knob-*.png  ->  layers/knob-*-base.png     metal, lights off, no pointer (never turns: the light on it stays put)
                         layers/knob-*-ring.png     the same picture with its ring lit (shown only up to the value)
                         layers/knob-*-pointer.png  the glowing pointer alone (turns)
Everything is his own pixels, enlarged 2x (Lanczos + light sharpening) for 200 % screens. Buttons are used uncut, 2x.
"""
import os
import numpy as np
from PIL import Image, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
SIZE = 512


def big(img, size=SIZE):
    a = np.asarray(img.convert("RGBA")).astype(np.float32) / 255
    a[..., :3] *= a[..., 3:]                                             # premultiplied: no dark fringes
    ch = [Image.fromarray(a[..., i]).resize((size, size), Image.LANCZOS) for i in range(4)]
    a = np.clip(np.stack([np.asarray(c) for c in ch], -1), 0, 1)
    rgb = np.where(a[..., 3:] > 1e-3, a[..., :3] / np.maximum(a[..., 3:], 1e-3), 0)
    out = Image.fromarray((np.dstack([np.clip(rgb, 0, 1), a[..., 3]]) * 255 + .5).astype(np.uint8))
    r, g, b, al = out.split()
    s = Image.merge("RGB", (r, g, b)).filter(ImageFilter.UnsharpMask(1.6, 60, 2))
    return Image.merge("RGBA", (*s.split(), al))


def ramp(x, a, b):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def sample(a, x, y):
    x = np.clip(x, 0, a.shape[1] - 1.001); y = np.clip(y, 0, a.shape[0] - 1.001)
    x0, y0 = x.astype(int), y.astype(int); fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    return (a[y0, x0] * (1 - fx) + a[y0, x0 + 1] * fx) * (1 - fy) + (a[y0 + 1, x0] * (1 - fx) + a[y0 + 1, x0 + 1] * fx) * fy


def knob(name, cx, cy):
    img = big(Image.open(f"{HERE}/original/knob-{name}.png"))
    a = np.asarray(img).astype(np.float32)
    k = SIZE / 256
    cx, cy = (cx + .5) * k - .5, (cy + .5) * k - .5
    # recentre, so the pointer turns about the middle of the picture
    yy, xx = np.mgrid[:SIZE, :SIZE].astype(np.float32)
    mid = (SIZE - 1) / 2
    a = sample(a, xx + cx - mid, yy + cy - mid)
    x, y = xx - mid, yy - mid
    r, th = np.hypot(x, y) / k, np.arctan2(x, -y)
    colour = a[..., 0] - a[..., 2] if name == "amber" else a[..., 2] - a[..., 0]

    # 1) take the pointer off: bridge the metal from both sides of it, along the brushing
    half = 13.0 / np.maximum(r, 12)
    side = []
    for s in (-1, 1):
        t = s * half
        side.append(sample(a, mid + np.sin(t) * r * k, mid - np.cos(t) * r * k))
    w = np.clip((th / half + 1) / 2, 0, 1)[..., None]
    bridge = side[0] * (1 - w) + side[1] * w
    inside = (np.abs(th) < half) & (r > 30) & (r < 97)
    clean = np.where(inside[..., None], bridge, a)

    # 2) lights off: the ring and its reflections lose their colour and most of their light
    grey = clean[..., :3].min(-1, keepdims=True) * .75 + clean[..., :3].mean(-1, keepdims=True) * .25
    m = (ramp(r, 76, 80))[..., None]
    hot = np.clip((clean[..., :3].max(-1) - 110) / 90, 0, 1) * (np.abs(th) < .35)      # white-hot part at the top
    lit = np.maximum(np.clip(colour / 160, 0, 1), hot)[..., None] * ramp(r, 90, 94)[..., None] * (1 - ramp(r, 112, 118))[..., None]
    tint = np.array([255, 150, 60] if name == "amber" else [60, 200, 255], np.float32)
    dark = grey * (1 - .82 * lit) + tint * .13 * lit
    base = clean.copy()
    base[..., :3] = clean[..., :3] * (1 - m) + dark * m
    # 3) lit ring layer
    ring = clean.copy(); ring[..., 3] *= ramp(r, 76, 80)
    # 4) pointer layer: his pointer's own cross-section (averaged where it lies on the cap), drawn with soft ends
    rows = (r > 50) & (r < 78) & (y < 0) & (np.abs(x) < 12 * k)
    xs = np.arange(-24, 25)
    cap = clean[..., :3]
    prof = np.stack([(np.maximum(a[..., :3] - cap * .85, 0))[rows & (np.abs(x - i) < .6)].mean(0) for i in xs])
    prof = (prof + prof[::-1]) / 2                                       # light added by the pointer, symmetrical
    prof *= 255 / prof.max()
    strength = prof.max(-1) / 255
    strength = np.clip((strength - .06) / .94, 0, 1) ** .8
    px = np.clip(x + 24, 0, 47.99); i0 = px.astype(int); fr = (px - i0)[..., None]
    col = prof[i0] * (1 - fr) + prof[i0 + 1] * fr
    st = strength[i0] * (1 - fr[..., 0]) + strength[i0 + 1] * fr[..., 0]
    d = -y / k                                                           # distance from the middle, up
    ends = ramp(d, 38, 42) * (1 - ramp(d, 83, 87))
    p = np.zeros_like(a)
    p[..., :3] = np.clip(col / np.maximum(st, .2)[..., None], 0, 255)
    p[..., 3] = 255 * st * ends * (np.abs(x) < 24)
    for n, l in (("base", base), ("ring", ring), ("pointer", p)):
        out = Image.fromarray(np.clip(l + .5, 0, 255).astype(np.uint8))
        out.save(f"{HERE}/layers/knob-{name}-{n}.png", optimize=True)


knob("amber", 127.34, 126.10)
knob("cyan", 127.05, 125.34)
for n in ("square-off", "square-on"):
    big(Image.open(f"{HERE}/original/{n}.png"), 256).save(f"{HERE}/layers/{n}.png", optimize=True)
for n in ("power-off", "power-on"):
    big(Image.open(f"{HERE}/original/{n}.png"), 384).save(f"{HERE}/layers/{n}.png", optimize=True)
