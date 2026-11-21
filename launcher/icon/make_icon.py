#!/usr/bin/env python3
"""Draws the launcher icon for T48 + One ROM: an EPROM (a DIP with its quartz window) on a blue tile, 88x88,
in the style of the Multitool's and Tabulous5's icons. Writes icon.png here. Wants Pillow."""
import os
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
S = 8; N = 88 * S


def p(v): return v * S


def tile(top, bottom, radius=20):
    g = Image.new("RGBA", (N, N))
    px = g.load()
    for y in range(N):
        t = y / (N - 1)
        c = tuple(round(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
        for x in range(N): px[x, y] = c
    sheen = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    ImageDraw.Draw(sheen).ellipse([-N * 0.3, -N * 0.95, N * 1.3, N * 0.42], fill=(255, 255, 255, 26))
    g.alpha_composite(sheen)
    mask = Image.new("L", (N, N), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, N - 1, N - 1], radius * S, fill=255)
    g.putalpha(mask)
    return g


im = tile((47, 129, 247), (24, 62, 140))
def chip(d, o, col=None):
    for k in range(6):                                                      # the legs, both sides
        y = p(19 + k * 9.6)
        d.rounded_rectangle([p(14) + o, y + o, p(26) + o, y + p(4.5) + o], p(1), fill=col or (214, 220, 230, 255))
        d.rounded_rectangle([p(62) + o, y + o, p(74) + o, y + p(4.5) + o], p(1), fill=col or (214, 220, 230, 255))
    d.rounded_rectangle([p(22) + o, p(12) + o, p(66) + o, p(78) + o], p(4), fill=col or (34, 38, 46, 255))  # the body
shadow = Image.new("RGBA", (N, N), (0, 0, 0, 0)); chip(ImageDraw.Draw(shadow), p(2), (0, 0, 0, 80)); im.alpha_composite(shadow)
d = ImageDraw.Draw(im); chip(d, 0)
d.ellipse([p(40), p(15), p(48), p(23)], fill=(20, 22, 28, 255))           # the notch
d.rounded_rectangle([p(31), p(33), p(57), p(59)], p(4), fill=(120, 150, 190, 255))   # the window
d.rounded_rectangle([p(34), p(36), p(54), p(56)], p(3), fill=(190, 140, 60, 255))    # the die under it
d.rectangle([p(38), p(40), p(50), p(52)], fill=(230, 190, 110, 255))
small = im.resize((88, 88), Image.LANCZOS)
small.save(os.path.join(HERE, "icon.png"))
im.resize((176, 176), Image.LANCZOS).save(os.path.join(HERE, "icon_big.png"))
print("wrote icon.png")
