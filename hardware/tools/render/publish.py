"""Turns the pictures of Blender into those of the docs: crop, numbers on the exploded view, JPEG.

    python publish.py <folder of the PNG> <docs/img>      # needs pillow
"""
import json
import sys

from PIL import Image, ImageDraw, ImageFont

SHOTS = {                                  # picture of Blender: name in the docs, width, crop (fractions)
    'hero': ('stage.jpg', 1920, None),
    'satellite': ('stage-satellite.jpg', 1600, None),
    'hook': ('stage-hook.jpg', 1600, None),
    'mount': ('led-bar-mount.jpg', 1600, None),
    'open': ('led-bar-open.jpg', 1600, None),
    'exploded': ('led-bar-exploded.jpg', 1400, (0.16, 0.0, 0.92, 0.87)),
}
NUMBERS = ['diffuser', 'led_card', 'lilypad', 'profile', 'corps', 'levier', 'adaptateur', 'bolt']
RIGHT = {'levier', 'adaptateur'}           # numbered on their right, the others on their left


def numbers(im, marks):
    k = 2                                  # drawn twice as large, for smooth edges
    lay = Image.new('RGBA', (im.width * k, im.height * k), (0, 0, 0, 0))
    d = ImageDraw.Draw(lay)
    font = ImageFont.load_default(size=30 * k)
    for n, name in enumerate(NUMBERS, 1):
        x, y = marks[name][0] * im.width * k, marks[name][1] * im.height * k
        s = 1 if name in RIGHT else -1
        cx, r = x + s * 74 * k, 23 * k
        d.line((cx, y, x + s * 10 * k, y), fill=(255, 255, 255, 230), width=2 * k)
        d.ellipse((cx - r, y - r, cx + r, y + r), fill=(18, 20, 22, 255), outline=(255, 255, 255, 255), width=2 * k)
        d.text((cx, y), str(n), font=font, fill=(255, 255, 255, 255), anchor='mm')
    im.paste(lay.resize(im.size, Image.LANCZOS), (0, 0), lay.resize(im.size, Image.LANCZOS))


src, dst = sys.argv[1:3]
for shot, (name, width, crop) in SHOTS.items():
    im = Image.open(f'{src}/{shot}.png').convert('RGB')
    if shot == 'exploded':
        numbers(im, json.load(open(f'{src}/{shot}.png.json')))
    if crop:
        im = im.crop(tuple(round(c * s) for c, s in zip(crop, im.size * 2)))
    if im.width > width:
        im = im.resize((width, round(im.height * width / im.width)), Image.LANCZOS)
    im.save(f'{dst}/{name}', quality=86, optimize=True, progressive=True)
    print(name, im.size)
