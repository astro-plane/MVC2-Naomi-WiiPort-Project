#!/usr/bin/env python3
"""Makes the channel's picture files (RGBA8 .tpl, the Wii's texture format) from the art. Needs Pillow.   python3 make_assets.py art.jpg"""
import struct
import sys
from PIL import Image


def tpl_rgba8(im, w, h):
    im = im.convert("RGBA").resize((w, h), Image.LANCZOS)
    pw, ph = (w + 3) & ~3, (h + 3) & ~3
    canvas = Image.new("RGBA", (pw, ph), (0, 0, 0, 0))
    canvas.paste(im, (0, 0))
    px = canvas.load()
    data = bytearray()
    for ty in range(0, ph, 4):
        for tx in range(0, pw, 4):
            ar, gb = bytearray(), bytearray()
            for y in range(4):
                for x in range(4):
                    r, g, b, a = px[tx + x, ty + y]
                    ar += bytes((a, r))
                    gb += bytes((g, b))
            data += ar + gb
    head = struct.pack(">IIIII", 0x0020AF30, 1, 12, 20, 0) + struct.pack(">HHII", h, w, 6, 0x40) + struct.pack(">IIIIfBBBB", 1, 1, 1, 1, 0.0, 0, 0, 0, 0)
    return head.ljust(0x40, b"\0") + bytes(data)


def main():
    art = sys.argv[1]
    im = Image.open(art).convert("RGB")
    w, h = im.size
    # the wide band of the art with the logo, for the banner's 400x180 and the icon's 110x49
    top = int(h * 0.10)
    open("assets/banner_title.tpl", "wb").write(tpl_rgba8(im.crop((0, top, w, top + int(w * 180 / 400))), 400, 180))
    open("assets/icon_title.tpl", "wb").write(tpl_rgba8(im.crop((0, top, w, top + int(w * 49 / 110))), 110, 49))


main()
