"""The Wii build's assembler as gcc runs it (-B): divw/divwu by 0 give quotient 0, as SHC's code did.

usage: divzero_as.py AS ARGS...    (the real assembler, then gcc's arguments for it)

    divw rD,rA,rB
becomes
    cmpwi 7,rB,0 / divw rD,rA,rB / bne+ 7,1f / li rD,0 / 1:
(cr7 is kept from the compiler with -ffixed-cr7 in wii/CMakeLists.txt: without it gcc did hold compares there across
a division, and the rewrite overwrote them). Numeric local label 1 is
reused safely: 'f' means the next one.
Known limit: a remainder (divw, mullw, subf) for a zero divisor gives the dividend, not 0.
"""
import os
import re
import subprocess
import sys
import tempfile

DIV = re.compile(r"^(\s*)(divw|divwu)(\.?)\s+(r?\d+)\s*,\s*(r?\d+)\s*,\s*(r?\d+)\s*$", re.M)


def fix(text):
    def sub(m):
        ind, op, dot, d, a, b = m.groups()
        if dot:
            return m.group(0)
        return (f"{ind}cmpwi 7,{b},0\n{ind}{op} {d},{a},{b}\n{ind}bne+ 7,1f\n{ind}li {d},0\n1:")
    return DIV.sub(sub, text)


def main():
    real, args = sys.argv[1], sys.argv[2:]
    inputs = [i for i, a in enumerate(args) if (a == "-" or a.endswith((".s", ".S"))) and (i == 0 or args[i - 1] != "-o")]
    if inputs:
        i = inputs[-1]
        text = sys.stdin.read() if args[i] == "-" else open(args[i]).read()
    else:
        i, text = None, sys.stdin.read()
    fd, path = tempfile.mkstemp(suffix=".s")
    try:
        with os.fdopen(fd, "w") as f:
            f.write(fix(text))
        if i is None:
            args.append(path)
        else:
            args[i] = path
        return subprocess.call([real] + args)
    finally:
        os.unlink(path)


if __name__ == "__main__":
    sys.exit(main())
