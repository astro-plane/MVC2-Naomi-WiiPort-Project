"""Spike: do the decomp's character data files (data/*.c) compile for big-endian PowerPC, with the same layout?

For every data/*.c: compile for powerpc (big-endian) and i386 (little-endian, same 32-bit layout rules as the SH-4)
with clang, and compare every defined symbol's size. Needs clang with the PowerPC and X86 targets and llvm-nm.
usage: spike_be_chardata.py PATH_TO_mvc2-naomi-dc_CHECKOUT
Checks sizes only: not byte contents, and not against the original ROM.
"""
import glob, os, subprocess, sys, tempfile

root = sys.argv[1]
CF = ["-O1", "-w", "-I", f"{root}/include", "-include", f"{root}/ports/port/include/port_prefix.h",
      "-ffreestanding", "-fno-pic", "-fno-asynchronous-unwind-tables", "-fno-ident"]
tmp = tempfile.mkdtemp()

def syms(src, target):
    o = os.path.join(tmp, "x.o")
    r = subprocess.run(["clang", "--target=" + target, *CF, "-c", src, "-o", o], capture_output=True, text=True)
    if r.returncode:
        return None
    nm = subprocess.run(["llvm-nm", "-S", "--defined-only", o], capture_output=True, text=True).stdout
    return {l.split()[3]: int(l.split()[1], 16) for l in nm.splitlines() if len(l.split()) == 4}

files = sorted(glob.glob(f"{root}/data/*.c"))
ok = bad = 0
for f in files:
    a, b = syms(f, "powerpc-unknown-eabi"), syms(f, "i386-unknown-none-elf")
    if a is not None and a == b:
        ok += 1
    else:
        bad += 1
        print("PROBLEM:", os.path.basename(f))
print(f"{len(files)} files: {ok} compile and match, {bad} problems")
