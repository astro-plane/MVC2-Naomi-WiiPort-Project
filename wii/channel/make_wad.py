#!/usr/bin/env python3
"""Builds the MVC2 channel's installable WAD from the forwarder's boot.dol.

  pip3 install libWiiPy
  python3 wii/channel/make_wad.py forwarder_boot.dol banner_sound_32k.wav MVC2.wad

The channel's frame is a channel that is known to install and show (the Homebrew Channel's own banner, as
ForwarderFactory's hbc-archive has it): its animated banner and icon are kept and only the title picture, the
sound, the name, the title id and the program are replaced. The WAD is fake-signed: install it with a WAD
manager on a console that has the signature patch (the Homebrew Channel's IOS patches), as any custom channel.
"""
import hashlib
import os
import struct
import sys
import urllib.request
import wave

from libWiiPy.archive import U8Archive
from libWiiPy.archive import lz77
from libWiiPy.archive.u8 import IMETHeader
from libWiiPy.title import Title

HERE = os.path.dirname(os.path.abspath(__file__))
TEMPLATE_URL = "https://raw.githubusercontent.com/ForwarderFactory/hbc-archive/main/forwarders/Green%20HBC%20-%20GHBC.wad"
IOS_TID = "000000010000003a"  # IOS58, the one the Homebrew Channel runs on
TITLE_ID = "000100014d564332"  # 0001 0001 "MVC2"
NAME = "Marvel vs. Capcom 2"


# ---- the sound: mono 32 kHz DSP-ADPCM (the banner's BNS), using the coefficients of the frame channel's own sound ----
def dsp_encode(pcm, coefs):
    out = bytearray()
    h1 = h2 = 0
    for pos in range(0, len(pcm), 14):
        frame = pcm[pos:pos + 14] + [0] * (14 - len(pcm[pos:pos + 14]))
        best = None
        for idx in range(8):
            c1, c2 = coefs[2 * idx], coefs[2 * idx + 1]
            for sc in range(13):
                scale = 1 << sc
                a, b, err, nibs, clip = h1, h2, 0, [], False
                for x in frame:
                    p = c1 * a + c2 * b
                    n = int(round((x * 2048 - 1024 - p) / (scale * 2048.0)))
                    if n > 7 or n < -8:
                        clip = True
                        n = max(-8, min(7, n))
                    s = ((n * scale * 2048) + 1024 + p) >> 11
                    s = max(-32768, min(32767, s))
                    err += (s - x) * (s - x)
                    nibs.append(n)
                    b, a = a, s
                if best is None or err < best[0]:
                    best = (err, idx, sc, nibs, a, b)
                if not clip:
                    break   # a larger scale only adds error
        _, idx, sc, nibs, h1, h2 = best
        out.append((idx << 4) | sc)
        for i in range(0, 14, 2):
            out.append(((nibs[i] & 15) << 4) | (nibs[i + 1] & 15))
    return bytes(out)


def dsp_decode(data, coefs, n):
    out, h1, h2 = [], 0, 0
    for f in range(0, len(data), 8):
        idx, sc = data[f] >> 4, data[f] & 15
        c1, c2 = coefs[2 * idx], coefs[2 * idx + 1]
        for i in range(14):
            nib = (data[f + 1 + i // 2] >> (4 if i % 2 == 0 else 0)) & 15
            nib = nib - 16 if nib > 7 else nib
            s = ((nib * (1 << sc) * 2048) + 1024 + c1 * h1 + c2 * h2) >> 11
            s = max(-32768, min(32767, s))
            out.append(s)
            h2, h1 = h1, s
    return out[:n]


def make_bns(template_bns, wav_path):
    w = wave.open(wav_path)
    if w.getframerate() != 32000 or w.getnchannels() != 1 or w.getsampwidth() != 2:
        sys.exit("the sound must be a 32000 Hz mono 16-bit wav")
    raw = w.readframes(w.getnframes())
    pcm = list(struct.unpack("<%dh" % (len(raw) // 2), raw))
    coefs = list(struct.unpack(">16h", template_bns[0x50:0x70]))
    frames = dsp_encode(pcm, coefs)
    back = dsp_decode(frames, coefs, len(pcm))
    err = sum((a - b) ** 2 for a, b in zip(pcm, back))
    sig = sum(a * a for a in pcm) or 1
    print("sound: %d samples, ADPCM round trip %.1f dB" % (len(pcm), 10 * __import__("math").log10(sig / (err or 1))))
    head = bytearray(template_bns[:0x80])
    head[0x29] = 0                                   # no loop
    struct.pack_into(">I", head, 0x30, 0)            # loop start
    struct.pack_into(">I", head, 0x34, len(pcm))     # samples
    struct.pack_into(">H", head, 0x72, frames[0])    # first frame's header
    data = b"DATA" + struct.pack(">I", len(frames) + 8) + frames
    struct.pack_into(">I", head, 0x08, 0x80 + len(data))
    if len(template_bns) < 0x88 or template_bns[0x80:0x84] != b"DATA":
        sys.exit("the frame channel's sound is not laid out as expected")
    return bytes(head) + data


# ---- the pictures and archives ----
def imd5(payload):
    return b"IMD5" + struct.pack(">I", len(payload)) + b"\0" * 8 + hashlib.md5(payload).digest() + payload


def u8_replace(u8, files):
    a = U8Archive()
    a.load(u8)
    for i, name in enumerate(a.file_name_list):
        if name in files:
            a.file_data_list[i] = files[name]
            a.u8_node_list[i].size = len(files[name])
    return a.dump()


def u8_files(u8):
    a = U8Archive()
    a.load(u8)
    return dict(zip(a.file_name_list, a.file_data_list))


def main():
    dol_path, wav_path, out = sys.argv[1:4]
    cache = os.path.join(HERE, "template.wad")
    if not os.path.exists(cache):
        print("fetching the frame channel...")
        urllib.request.urlretrieve(TEMPLATE_URL, cache)
    t = Title()
    t.load_wad(open(cache, "rb").read())
    c0 = t.get_content_by_index(0)
    outer = u8_files(c0[0x640:])

    banner = lz77.decompress_lz77(outer["banner.bin"][32:])
    icon = lz77.decompress_lz77(outer["icon.bin"][32:])
    banner = u8_replace(banner, {"banner_title.tpl": open(os.path.join(HERE, "assets/banner_title.tpl"), "rb").read()})
    icon = u8_replace(icon, {"icon_title.tpl": open(os.path.join(HERE, "assets/icon_title.tpl"), "rb").read()})
    bns = make_bns(outer["sound.bin"][32:], wav_path)

    new_outer = u8_replace(c0[0x640:], {
        "banner.bin": imd5(lz77.compress_lz77(banner)),
        "icon.bin": imd5(lz77.compress_lz77(icon)),
        "sound.bin": imd5(bns),
    })
    imet = IMETHeader()
    imet.load(c0[0x40:0x640])
    imet.sizes = [len(icon), len(banner), len(bns)]
    imet.channel_names = [NAME if n else "" for n in imet.channel_names]
    content0 = b"\0" * 0x40 + imet.dump() + new_outer

    t.set_content(content0, 0)
    t.set_content(open(dol_path, "rb").read(), 1)
    t.content.remove_content_by_index(2)
    t.tmd.num_contents = 2
    t.tmd.content_records = t.tmd.content_records[:2]
    t.tmd.boot_index = 1
    t.tmd.ios_tid = IOS_TID
    t.tmd.ios_version = 58
    t.set_title_id(TITLE_ID)
    t.set_title_version(1)
    t.fakesign()
    open(out, "wb").write(t.dump_wad())

    # read it back: contents decrypt and match their hashes
    v = Title()
    v.load_wad(open(out, "rb").read())
    assert v.get_content_by_index(0) == content0
    assert v.get_content_by_index(1) == open(dol_path, "rb").read()
    print("wrote", out, os.path.getsize(out), "bytes; title", v.tmd.title_id, "boot index", v.tmd.boot_index, "IOS", v.tmd.ios_tid)


main()
