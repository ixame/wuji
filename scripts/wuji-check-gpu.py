"""Compile WujiGpu.c by itself against existing iPadOS 27 generated headers. Never links or packages."""
import os, hashlib, json, tempfile, subprocess, sys, time
from pathlib import Path
start=time.perf_counter()
here=Path(__file__).resolve().parent
root=here.parents[1]
tree=root/'UniXNU/out/wuji/ipados-27.0.1-24A446/wuji_ipados27/tree'
gpu=tree/'build/native-legacy-display/gpu'
record=tree/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/wuji_ufs.o.json'
source=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else here.parent/'package/WujiGpu.c'
rc=json.loads(record.read_text().strip().rstrip(','))
flags=rc['arguments']
if flags.count('-o')!=1 or flags.count(rc['file'])!=1 or '-c' not in flags or not (gpu/'wuji_gpu_fw.h').is_file():
    sys.exit('Missing generated headers or unsupported compile record')
with tempfile.TemporaryDirectory() as tmp:
    out=Path(tmp)/'gpu.o'
    cmd=[]
    i=0
    while i<len(flags):
        arg=flags[i]
        if arg==rc['file']: cmd.append(str(source))
        elif arg in ('-o','-MF','-MJ','-MT'):
            if arg=='-o': cmd.extend(['-o',str(out)])
            i+=1
        elif arg=='-Xclang' and flags[i+1].startswith('-W'): i+=1
        elif arg.startswith(('-M','-serialize','-index','-save','-fmodules','-dependency','@')):
            sys.exit('Unexpected compiler output option: '+arg)
        elif not arg.startswith('-W'): cmd.append(arg)
        i+=1
    cmd+=['-Wall','-Wextra','-Werror','-mgeneral-regs-only','-I',str(tree/'.cache/xnu-work/osfmk'),'-I',str(source.parent),
          '-I',str(tree/'kits/ArmSmmu4K'),'-I',str(gpu),'-Wno-unused-function','-Wno-unused-parameter','-Wno-sign-compare',
          '-Wno-missing-field-initializers']
    env=dict(os.environ,TMPDIR=tmp)
    env.pop('SDKROOT',None)
    subprocess.run(cmd,cwd=rc['directory'],env=env,check=True)
    print(source, out.stat().st_size, 'bytes', hashlib.sha256(out.read_bytes()).hexdigest(), round(time.perf_counter()-start,3),'seconds')
