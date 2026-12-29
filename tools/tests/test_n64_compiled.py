#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The N64 finder on a small C program compiled 60 ways (three ABIs, five optimisation levels, four sets of
options) with the clang and lld at hand, against the linker's list of functions. Skipped without them, or when clang can't
compile for MIPS (Visual Studio's can't).

  python test_n64_compiled.py [--help] [unittest's options]
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from mips import flow, vr4300                          # noqa: E402
from mips.n64_finder import N64Program                 # noqa: E402

TOOLS = ('clang', 'ld.lld', 'llvm-nm', 'llvm-objcopy')
OPTIONS = ('', '-mllvm -mips-tail-calls=1', '-mllvm -disable-mips-delay-filler',
           '-ffunction-sections -falign-functions=16')
SOURCE = r"""
typedef unsigned u32; typedef unsigned long long u64; typedef unsigned char u8;
extern volatile u32 sink[]; extern int (*volatile hook)(int);
__attribute__((noreturn,noinline)) void die(int c){ sink[0]=c; for(;;) sink[1]++; }
__attribute__((noinline)) int leaf(int a){ return a*3+1; }
__attribute__((noinline)) int checked(int a){ if(a<0) die(a); return leaf(a)+2; }
__attribute__((noinline)) int always_dies(int a){ sink[3]=a; leaf(a); die(a); }
int after_dead(int a){ return a^0x55; }
__attribute__((noinline)) int sw(int x,int y){ switch(x){ case 0:return y+1; case 1:return y*7; case 2:return leaf(y); case 3:return y^3; case 4:return y/5; case 5: return hook(y); case 6: sink[4]=y; return 9; case 9: return y-9; default:return -1; } }
__attribute__((noinline)) int swoff(int x,int y){ int r=0; for(int i=0;i<y;i++){ switch(x+i){ case 100:r+=1;break; case 101:r*=7;break; case 102:r+=leaf(y);break; case 103:r^=3;break; case 104:r/=5;break; case 105:r+=hook(r);break; case 106:r-=y;break; case 107: sink[5]=r; break; default: if(r==77) return r; } } return r; }
__attribute__((noinline)) int sw8(u8 *p,int n){ int r=0; while(n--){ switch(*p++ & 7){ case 0:r+=1;break; case 1:r*=7;break; case 2:r+=leaf(n);break; case 3:r^=3;break; case 4:r/=5;break; case 5:r+=hook(r);break; case 6:r-=n;break; case 7: sink[6]=r; break; } } return r; }
__attribute__((noinline)) int two(int a,int b){ int r=sw(a,b); switch(b){ case 1:r+=1;break; case 2:r*=7;break; case 3:r+=leaf(r);break; case 4:r^=31;break; case 5:r/=5;break; case 6: return swoff(r,a);} return r+sw8((u8*)sink,r); }
static int cb1(int a){ return a+sink[7]; } static int cb2(int a){ if(a>3) die(4); return a-sink[8]; }
int (*const table[])(int)={cb1,cb2,leaf,after_dead};
void set(int i){ hook=table[i&3]; } void set2(void){ hook=cb2; }
u64 wide(u64 a,u64 b){ return a*b+(a/(b|1))-(a%(b|3)); }
double fl(double a,float b){ return a>b? a*b : a/b+1.0; }
float big(float *p,int n){ float s=0; for(int i=0;i<n;i++){ if(p[i]!=0) s+=p[i]*p[n-i]; else s-=1; } return s; }
int bigframe(int n){ volatile int buf[20000]; for(int i=0;i<n;i++) buf[i]=i; return buf[n/2]; }
int dyn(int n){ int b[n+1]; for(int i=0;i<=n;i++) b[i]=leaf(i); return b[n]; }
int rec(int n){ return n<2?1:rec(n-1)+rec(n-2); }
void start(void){ sink[9]=two(sink[1],sink[2])+checked(3)+always_dies(2); }
__attribute__((noinline)) int tail(int a){ return leaf(a+1); }
int empty(void){return 0;} void nothing(void){}
long long shifts(long long a,int n){ return (a<<n)^(a>>(n+3)); }
int strcmpx(const char*a,const char*b){ while(*a&&*a==*b){a++;b++;} return *a-*b; }
volatile u32 sink[16]={1}; int (*volatile hook)(int)=leaf;
"""
LINK = """SECTIONS { . = 0x80001000; .text : { *(.text*) } .rodata : { *(.rodata*) } .data : { *(.data*) *(.sdata*) }
.bss : { *(.bss*) *(.sbss*) *(COMMON) }
/DISCARD/ : { *(.reginfo) *(.MIPS*) *(.pdr) *(.comment) *(.note*) *(.eh_frame*) *(.debug*) } }
"""


def has_mips():
    return 'mips64' in subprocess.run(['clang', '--print-targets'], capture_output=True, text=True).stdout


@unittest.skipUnless(all(map(shutil.which, TOOLS)), 'needs clang, lld and the llvm tools')
@unittest.skipUnless(shutil.which('clang') and has_mips(), 'this clang has no MIPS')
class Compiled(unittest.TestCase):
    def test_every_way(self):
        count = 0
        with tempfile.TemporaryDirectory() as folder:
            def tool(line):
                return subprocess.run(line.split(), cwd=folder, check=True, capture_output=True, text=True).stdout
            for name, text in (('a.c', SOURCE), ('a.ld', LINK)):
                with open(os.path.join(folder, name), 'w', encoding='utf-8') as f:
                    f.write(text)
            for target, cpu, abi in (('mips-linux-gnu', 'mips2', '32'), ('mips64-linux-gnuabin32', 'mips3', 'n32'),
                                     ('mips64-linux-gnuabi64', 'mips3', '64')):
                for level in ('O0', 'O1', 'O2', 'O3', 'Os'):
                    for options in OPTIONS:
                        with self.subTest(f'{abi} {level} {options}'):
                            tool(f'clang --target={target} -{cpu} -mabi={abi} -mno-abicalls -fno-pic -G0 -{level} {options} '
                                 '-fno-builtin -ffreestanding -w -c a.c -o a.o')
                            tool('ld.lld --unresolved-symbols=ignore-all -T a.ld -e start a.o -o a.elf')
                            tool('llvm-objcopy -O binary a.elf a.bin')
                            want, start = {}, None
                            for line in tool('llvm-nm -S a.elf').splitlines():
                                p = line.split()
                                if len(p) == 4 and p[2] in 'tT':
                                    want[int(p[0], 16) & 0xFFFFFFFF] = int(p[1], 16)
                                    start = int(p[0], 16) & 0xFFFFFFFF if p[3] == 'start' else start
                            with open(os.path.join(folder, 'a.bin'), 'rb') as f:
                                p = N64Program(vr4300.VR4300, [flow.Piece(0x80001000, f.read())], [start]).find()
                            self.assertEqual({a: b - a for a, b in map(p.span, p.functions)}, want)
                            self.assertEqual((p.unknown_jumps, len(p.tables)), ([], 4))
                            # (one table is read through a mask, which proves nothing; with 64-bit pointers, which
                            # no N64 game has, the length of others is only read)
                            self.assertTrue(abi == '64' or all(t.proven or len(t.targets) == 8 for t in p.tables.values()))
                            count += 1
        self.assertEqual(count, 60)


if __name__ == '__main__':
    if '--help' in sys.argv or '-h' in sys.argv:
        print(__doc__)
    unittest.main()
