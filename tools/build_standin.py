#!/usr/bin/env python3
"""Builds the service stand-in module (third_party/kaihen-standin) as the plain NSO N Launcher embeds:
build/standin/subsdk. The same steps as its Makefile, without make (the Windows SDK has none)."""
import argparse, os, subprocess, sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
EXE='.exe' if os.name=='nt' else ''
SRC=ROOT/'third_party/kaihen-standin/standin'

def build(sdk,support=''):
    sdk=Path(sdk);out=ROOT/'build/standin';out.mkdir(parents=True,exist_ok=True)
    env=dict(os.environ,DEVKITPRO=sdk.as_posix());env['PATH']=str(sdk/'devkitA64/bin')+os.pathsep+support+os.pathsep+env.get('PATH','')
    def run(args):subprocess.run([str(s) for s in args],env=env,check=True)
    cc=sdk/f'devkitA64/bin/aarch64-none-elf-gcc{EXE}'
    arch=['-mcpu=cortex-a78c+crypto','-mtp=soft','-fPIC']
    cflags=[*arch,'-std=gnu11','-O2','-Wall','-Wextra','-Werror','-fvisibility=hidden','-ffunction-sections','-fno-stack-protector',
            '-ffreestanding','-D__SWITCH__','-D__SWITCH2__',f'-I{(sdk/"libounce/include").as_posix()}',f'-I{(SRC.parent/"libkaihen/include").as_posix()}']
    objs=[]
    for name in ('crt0.s','hooks.s','standin.c'):
        obj=out/(Path(name).stem+'.o');objs.append(obj)
        run([cc,*(cflags if name.endswith('.c') else arch),'-c',SRC/'source'/name,'-o',obj])
    elf=out/'standin.elf'
    run([cc,*arch,'-nostartfiles','-shared',f'-Wl,-T,{(SRC/"standin.ld").as_posix()}','-Wl,--gc-sections','-Wl,-z,text','-Wl,--build-id=sha1',
         '-Wl,--hash-style=sysv','-Wl,-init=standinInit','-Wl,-Bsymbolic','-Wl,--exclude-libs=ALL',*objs,
         f'-L{(sdk/"libounce/lib").as_posix()}','-lounce_core','-lc','-lgcc','-o',elf])
    run([sdk/f'tools/bin/elf2nso{EXE}',elf,out/'subsdk.lz4'])
    nso=out/'subsdk'
    run([sys.executable,SRC/'nso_plain.py',out/'subsdk.lz4',nso])
    data=nso.read_bytes()
    for magic in (b'NX2STANDIN-SAC1',b'NX2STANDIN-SAV1',b'NX2STANDIN-LOG1',b'NX2STANDIN-LGO1',b'NX2STANDIN-AOC1'):
        if magic not in data:raise RuntimeError(f'stand-in module lacks its {magic.decode()} block: N Launcher could not configure it')
    return nso

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--sdk',required=True);p.add_argument('--support',default='');a=p.parse_args()
    print(build(a.sdk,a.support))
