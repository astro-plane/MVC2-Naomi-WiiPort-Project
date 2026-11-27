"""Spike 5: compile upstream's port layers (board, Sega library layer, sound, soft renderer, Dreamcast parts) for
big-endian PowerPC with clang against the real libogc + newlib headers copied from a devkitPro install.
usage: spike_ppc_port.py UPSTREAM_CHECKOUT SDK_DIR   (SDK_DIR holds libogc-include/ and newlib-include/)
Note: nlmath.c/nlproj.c need the game flags (-include port_prefix.h, -std=gnu89), rd_soft.c needs -D__3DS__ (its
single-thread branch of rd_sys.h); this script compiles the other files and reports those three as expected failures."""
import glob,subprocess,os,collections,sys,concurrent.futures as cf
R=sys.argv[1]; P=R+"/ports/port"; S=sys.argv[2]
srcs=[P+"/naomi/"+f for f in ("naomi_board.c","naomi_rom.c","naomi_zip.c","naomi_m1.c","nl_am.c")]
srcs+=[P+"/sys/fmac_int.c"]
srcs+=[P+"/nl/"+f for f in ("nl_xmtr.c","nl_tex.c","nl_lz.c","nl_sprite.c","nl_strip.c","nl_fog.c","nl_sys.c","nl_obj.c","nl_trig.c","nl_work.c","nl_matha.c")]
srcs+=[P+"/render/rd.c",P+"/render/rd_soft.c"]
srcs+=[P+"/snd/"+f for f in ("arm7.c","aica.c","aica_dsp_jit.c","snd_drv.c","snd_nl.c","s3l.c")]
srcs+=[P+"/dc/"+f for f in ("dc_board.c","dc_gd.c","dc_shinobi.c","dc_adx.c","dc_vmu.c","dc_image.c")]
srcs+=[R+"/src/lib/libnaomi/nlmath.c",R+"/src/lib/libnaomi/nlproj.c"]
CF=["--target=powerpc-unknown-eabi","-nostdinc","-isystem",S+"/newlib-include","-isystem",S+"/libogc-include",
    "-isystem",subprocess.check_output(["clang","-print-resource-dir"],text=True).strip()+"/include",
    "-DGEKKO","-DHW_RVL","-mcpu=750","-O2","-std=gnu17","-fwrapv","-fno-strict-aliasing","-fsigned-char","-Wall","-Wno-unused",
    "-fno-short-enums","-I",P+"/include","-I",P+"/sys","-I",P+"/render","-I",P+"/nl","-I",P+"/snd","-I",R+"/include",
    "-I",R+"/src/lib/libnaomi","-DTARGET_DC"]
os.makedirs("/tmp/ppc/p",exist_ok=True)
def one(f):
    o="/tmp/ppc/p/"+os.path.basename(f)[:-2]+".o"
    r=subprocess.run(["clang",*CF,"-c",f,"-o",o],capture_output=True,text=True)
    return f,r.returncode,[l for l in r.stderr.splitlines() if "error" in l]
bad=[]
with cf.ThreadPoolExecutor(8) as ex:
    for f,rc,e in ex.map(one,srcs):
        if rc: bad.append((os.path.basename(f),e))
print("port sources:",len(srcs),"| failed:",len(bad))
for f,e in bad:
    print("==",f,len(e),"errors");
    for l in e[:4]: print("  ",l.split("/")[-1][:150])
