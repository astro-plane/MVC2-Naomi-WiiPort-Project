#!/usr/bin/env python3
"""Copies the music files (ADX_*.BIN) out of the disc image's track 3 into a folder.

  python3 wii/tools/extract_adx.py "/Volumes/WII SD/mvc2/disc/Marvel vs. Capcom 2 (USA) (Track 3).bin" ~/mvc2-wii/adx
"""
import os
import struct
import sys

HD_FIRST = 45000  # track 3's first sector
SECTOR = 2048


def main():
    track, out = sys.argv[1], os.path.expanduser(sys.argv[2])
    size = os.path.getsize(track)
    f = open(track, "rb")
    # raw 2352-byte sectors (data from byte 16) unless the first volume descriptor is plain 2048
    raw = True
    for stride, skip in ((2352, 16), (2048, 0)):
        f.seek(16 * stride + skip)
        if f.read(6)[1:6] == b"CD001":
            raw = stride == 2352
            stride_, skip_ = stride, skip
            break
    else:
        sys.exit("no ISO 9660 volume found in " + track)

    def read(lba, nbytes):
        n = (nbytes + SECTOR - 1) // SECTOR
        buf = bytearray()
        for i in range(n):
            f.seek((lba - HD_FIRST + i) * stride_ + skip_)
            buf += f.read(SECTOR)
        return bytes(buf[:nbytes])

    f.seek(16 * stride_ + skip_)
    pvd = f.read(SECTOR)
    root = pvd[156:190]
    root_lba, root_len = struct.unpack("<I", root[2:6])[0], struct.unpack("<I", root[10:14])[0]
    found = []

    def walk(lba, length, path):
        data = read(lba, length)
        p = 0
        while p < len(data):
            n = data[p]
            if n == 0:
                p = (p // SECTOR + 1) * SECTOR
                continue
            rec = data[p:p + n]
            p += n
            elba, elen = struct.unpack("<I", rec[2:6])[0], struct.unpack("<I", rec[10:14])[0]
            isdir = rec[25] & 2
            name = rec[33:33 + rec[32]].decode("latin1").split(";")[0]
            if name in ("\x00", "\x01") or not name:
                continue
            if isdir:
                walk(elba, elen, path + name + "/")
            else:
                found.append((path + name, elba, elen))

    walk(root_lba, root_len, "")
    os.makedirs(out, exist_ok=True)
    n = 0
    for name, lba, length in found:
        base = os.path.basename(name)
        if base.upper().startswith("ADX_"):
            with open(os.path.join(out, base), "wb") as o:
                o.write(read(lba, length))
            n += 1
            print(base, length)
    print(n, "files in", out)


main()
