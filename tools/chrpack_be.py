"""chrpack.py for a big-endian host: packs the characters' parts (built for big-endian PowerPC) with the same LZ,
reading and writing 16-bit words and 32-bit offsets in big-endian order. The packer imports upstream's `pack`
logic unchanged except for the final struct.pack format.
usage: chrpack_be.py UPSTREAM_CHECKOUT DIR OUT [CHAR_COUNT]
"""
import importlib.util, struct, sys
from pathlib import Path

up = Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("chrpack", up / "tools" / "chrpack.py")
cp = importlib.util.module_from_spec(spec); spec.loader.exec_module(cp)
E_ = ">"

def pack_be(words):
    le = cp.pack(words)                        # upstream's output: little-endian words
    n = len(le) // 2
    return struct.pack(E_ + "%dH" % n, *struct.unpack("<%dH" % n, le))

def main():
    folder, out = Path(sys.argv[2]), Path(sys.argv[3])
    count = int(sys.argv[4]) if len(sys.argv) > 4 else cp.CHARACTERS
    table, packs = [], b""
    for no in range(count):
        parts = [cp.pad((folder / (name % no + ".bin")).read_bytes()) for name in cp.PARTS]
        offs, at = [], 0x40
        for p in parts:
            offs.append(at); at += len(p)
        whole = struct.pack(E_ + "16I", *offs, *[0] * 7) + b"".join(parts)
        table.append(0x100 + len(packs))
        packs += cp.pad(pack_be(struct.unpack(E_ + "%dH" % (len(whole) // 2), whole)))
    data = struct.pack(E_ + "64I", *table, *[0] * (64 - count)) + packs
    out.write_bytes(data)

if __name__ == "__main__":
    main()
