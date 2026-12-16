"""Compile production functions against RAM-backed host doubles."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


def source(name):
    return (ROOT/'package'/name).read_text()


def function(text, start, end='\n}'):
    pos = text.index(start)
    return text[pos:text.index(end, pos)+len(end)] + '\n'


class Drivers(unittest.TestCase):
    def check_cpp(self, body):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'driver'
            subprocess.run([os.environ.get('CXX','c++'), '-std=c++17', '-x','c++',
                            '-UNDEBUG','-', '-o',exe], check=True, timeout=30,
                           input='#include <cassert>\n#include <cstdint>\n'+body, text=True)
            subprocess.run([exe], check=True, timeout=5)

    def test_cpu_domain_caps(self):
        patch = (ROOT/'patches/xnu-12377/0011-wuji-sm8850-cpufreq.patch').read_text()
        code = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+'))
        self.check_cpp("""
struct Domain { unsigned levels, khz[3]; };
Domain cpu_dom[] = {{3,{500000,1000000,1500000}}, {2,{900000,2000000}}};
uint32_t cpu_bcap[2];
void
""" + function(code, 'pandora_cpu_body_cap(uint32_t') + """
int main(){
    pandora_cpu_body_cap(999999, 2000000);
    assert(cpu_bcap[0]==0 && cpu_bcap[1]==1);
    pandora_cpu_body_cap(1000000, 1);
    assert(cpu_bcap[0]==1 && cpu_bcap[1]==0);
    pandora_cpu_body_cap(3000000, 0);
    assert(cpu_bcap[0]==2 && cpu_bcap[1]==~0u);
}
""")

    def test_buttons(self):
        src = source('ButtonProbe.cpp')
        constants = '\n'.join(line for line in src.splitlines() if line.startswith('constexpr')
                              and ('kReportPower' in line or 'kRtSts' in line))
        self.check_cpp(constants+"""
struct { unsigned va[2]; } gObs, gTlmm;
unsigned gArb,gPon,native_buttons_stats[10],failure;
bool gVolumeUp;
uint8_t status;
int br_read8(unsigned*, unsigned*, unsigned, unsigned, uint8_t *p) {
    *p=status; return failure;
}
"""+function(src,'uint32_t pressed()')+"""
int main(){
    assert(pressed()==0);
    gVolumeUp=true;
    for(unsigned i=0;i<8;++i){
        gTlmm.va[1]=!(i&2);
        status=((i&1)<<7)|((i&4)<<4);
        assert(pressed()==i*2);
    }
    failure=1;
    assert(pressed()==4 && native_buttons_stats[9]==1);
}
""")

    def test_brightness(self):
        src = source('WujiBacklight.cpp')
        constants = '\n'.join(line for line in src.splitlines() if line.startswith('constexpr')
                              and ('kMaxNits =' in line or 'kMaxLevel =' in line))
        self.check_cpp(constants+'\n'+function(src,'static uint32_t levelForNits','\n    }')+"""
int main(){
    assert(!levelForNits(-1) && !levelForNits(0) && levelForNits(1)==1);
    assert(levelForNits(250<<16)==2048 && levelForNits(INT32_MAX)==4095);
    for(int i=1;i<=501;++i) assert(levelForNits(i<<16)>=levelForNits((i-1)<<16));
}
""")

    def test_command_dma(self):
        self.check_cpp("""
#define WUJI_LOG(...) ((void)0)
unsigned reg[512], commandAddress=123, kicks, delays;
bool finish=true, allow=true;
bool fill(const uint32_t *words,unsigned n){return words && n==2 && allow;}
auto fillPacket=&fill;
unsigned rd(unsigned off){return reg[off];}
void wr(unsigned off,unsigned v){
    reg[off]=off==0x110 ? 0 : v;
    if(off==0x90){
        assert(reg[0x48]==123 && reg[0x4c]==8);
        ++kicks; reg[0x110]=finish;
    }
}
void IODelay(unsigned){++delays;}
"""+function(source('WujiBacklight.cpp'),'enum class DmaResult')+"""
int main(){
    unsigned words[2]={};
    reg[0x48]=42; reg[0x4c]=9; reg[0x3c]=77;
    assert(commandKick(words,5)==DmaResult::skipped);
    allow=false;
    assert(commandKick(words,4)==DmaResult::skipped);
    allow=true; reg[8]=4;
    assert(commandKick(words,8)==DmaResult::skipped && delays==400);
    reg[8]=0; reg[0x15c]=0x10000;
    assert(commandKick(words,8)==DmaResult::skipped && !kicks);
    reg[0x15c]=0;
    assert(commandKick(words,8)==DmaResult::complete && kicks==1);
    assert(reg[0x48]==42 && reg[0x4c]==9 && reg[0x3c]==77);
    finish=false;
    assert(commandKick(words,8)==DmaResult::timeout && kicks==2);
    assert(reg[0x48]==42 && reg[0x4c]==9 && reg[0x3c]==77);
    assert(!commandAddress && !fillPacket);
    assert(commandKick(words,8)==DmaResult::skipped && kicks==2);
}
""")

    def test_direct_flip(self):
        src = source('WujiDpuPresent.cpp')
        start = src.index('void present(const Frame &f)')
        end = src.index('const uint32_t committed',start)
        self.check_cpp("""
#define WUJI_LOG(...) ((void)0)
struct Memory { uint64_t bytes; uint64_t getLength(){return bytes;} };
struct Frame { unsigned format,width,height; uint64_t stride; Memory *memory; unsigned fence; };
struct Slot { unsigned iova; };
struct { unsigned panelW=2560,panelH=1600,stats[12]; Slot slots[1]; } g;
unsigned kBgrx8888=1,kFenceNs, fallbackCount, flips, waitError;
bool ready=true, show=true;
int slot;
bool wuji_dpu_ready(){return ready;}
int slotFor(Memory*){return slot;}
void releaseAll(){}
void fallback(const Frame&){++fallbackCount;}
uint64_t mach_absolute_time(){return 0;}
void absolutetime_to_nanoseconds(uint64_t,uint64_t*){}
int pandora_gpu_wait(unsigned,unsigned){return waitError;}
bool wuji_dpu_show(unsigned,unsigned){++flips;return show;}
"""+src[start:end]+"""
}
int main(){
    Memory mem{2560*1600*4};
    Frame good{1,2560,1600,10240,&mem,1};
    auto reject=[](Frame f){
        unsigned old=fallbackCount; present(f);
        assert(fallbackCount==old+1 && !flips);
    };
    Frame bad=good; bad.format=0; reject(bad);
    bad=good; bad.width--; reject(bad);
    bad=good; bad.height--; reject(bad);
    bad=good; bad.fence=0; reject(bad);
    --mem.bytes; reject(good); ++mem.bytes;
    mem.bytes=1ull<<32;
    bad=good; bad.stride=10236; reject(bad);
    bad.stride=10241; reject(bad);
    bad.stride=65536; reject(bad);
    ready=false; reject(good); ready=true;
    slot=-1; reject(good); slot=0;
    waitError=1; reject(good); waitError=0;
    mem.bytes=2560*1600*4;
    unsigned old=fallbackCount;
    present(good); assert(flips==1 && fallbackCount==old);
    show=false; present(good); assert(flips==2 && fallbackCount==old+1);
}
""")
