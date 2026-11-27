"""Spike 4: compile every Dreamcast game source for big-endian PowerPC with clang (not the real GCC build).
usage: spike_ppc_compile.py PATH_TO_mvc2-naomi-dc_CHECKOUT   (objects go to /tmp/ppc/o)
clang-only workarounds: no -fno-toplevel-reorder (GCC flag), incompatible-function-pointer and return-type errors off."""
import glob,subprocess,os,collections,sys,concurrent.futures as cf
R=sys.argv[1]; P=R+"/ports/port"
arc=sorted(glob.glob(R+"/src/*.c"))
arc=[f for f in arc if os.path.basename(f) not in ("shl23_00.c","at02_scene.c","pl_char.c")]
arc+= [P+"/game/shl23_00_host.c",P+"/game/at02_scene_host.c",P+"/game/pl_char_host.c"]
dcOnly=[f for f in sorted(glob.glob(R+"/src/dc/*.c")) if os.path.basename(f)!="strt2.c"]
names={os.path.basename(f) for f in dcOnly}
dc=[f for f in arc if os.path.basename(f) not in names]+dcOnly
CF=["--target=powerpc-unknown-eabi","-std=gnu89","-fwrapv","-fno-strict-aliasing","-fsigned-char","-w","-O1",
    "-fno-delete-null-pointer-checks","-include",P+"/include/port_prefix.h",
    "-fno-zero-initialized-in-bss","-fno-short-enums","-DTARGET_DC","-DBUILD_DATE=20000529",
    "-I",R+"/include","-I",R+"/src","-I",R+"/src/dc","-Wno-error=incompatible-function-pointer-types","-Wno-error=return-type","-Wno-incompatible-function-pointer-types","-Wno-return-type","-I",P+"/include","-ffreestanding","-fno-pic"]
os.makedirs("/tmp/ppc/o",exist_ok=True)
def one(f):
    o="/tmp/ppc/o/"+os.path.basename(f)[:-2]+".o"
    r=subprocess.run(["clang",*CF,"-c",f,"-o",o],capture_output=True,text=True)
    return f,r.returncode,[l for l in r.stderr.splitlines() if "error" in l][:2]
bad=[]
with cf.ThreadPoolExecutor(8) as ex:
    for f,rc,e in ex.map(one,dc):
        if rc: bad.append((os.path.relpath(f,R),e))
print("DC sources:",len(dc),"| failed:",len(bad))
c=collections.Counter()
for f,e in bad:
    msg=e[0].split("error:")[-1].strip()[:90] if e else "?"
    c[msg]+=1
for m,n in c.most_common(12): print(n,m)
print()
for f,e in bad[:12]: print(f, "|", (e[0].split("error:")[-1].strip()[:110] if e else ""))
