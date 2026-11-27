import subprocess,struct
from unicorn import *; from unicorn.ppc_const import *
nm={l.split()[2]:int(l.split()[0],16) for l in subprocess.check_output(["nm","t.elf"],text=True).splitlines() if len(l.split())==3}
code=open("t.bin","rb").read()
mu=Uc(UC_ARCH_PPC,UC_MODE_PPC32|UC_MODE_BIG_ENDIAN)
mu.mem_map(0x10000,0x200000); mu.mem_map(0x0,0x10000); mu.mem_write(0x10000,code)
def call(fn,*a):
    mu.reg_write(UC_PPC_REG_1,0x1F0000)
    for i,v in enumerate(a): mu.reg_write(UC_PPC_REG_3+i,v&0xffffffff)
    mu.reg_write(UC_PPC_REG_LR,0x2000); 
    mu.emu_start(nm[fn],0x2000,count=200000)
    return mu.reg_read(UC_PPC_REG_3)
# FPU on
msr=mu.reg_read(UC_PPC_REG_MSR); mu.reg_write(UC_PPC_REG_MSR,msr|0x2000)
r=call("run"); print("run ->",hex(r))
li=struct.unpack(">I",mu.mem_read(nm["li"],4))[0]
log=[struct.unpack(">i",mu.mem_read(nm["log_"]+4*i,4))[0] for i in range(li)]
print("log",log)
exp=0x1111+(0+1+2)+0x2222+int((3.25+1.5)*4)
print("expected run",hex(exp&0xffffffff))
print("div:",[ (call("dv",a,b)) for a,b in [(7,2),(-7,2),(5,0),(-5,0)]], "dvu:",[call("dvu",a,b) for a,b in [(9,3),(5,0),(0xffffffff,0)]])
