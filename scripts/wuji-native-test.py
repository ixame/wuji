"""Check the native Wuji GPU profile against the DT and exercise driver decisions without hardware."""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

src = Path(sys.argv[1]).read_text()
profile = json.loads((Path(__file__).resolve().parents[1]/'patches/gpu-lab/wuji.json').read_text())


def extract(start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


def function(name):
    start = 'static uint32_t\n' + name + '('
    return extract(start, '\n}') + '\n}\n'


rows = profile['gpu']
assert len(rows) == 19 and rows[-1]['hz'] == 1300000000 and profile['initial_hz'] == 222000000
for table in ('legacy','kgsl'):
    data = extract('gpu_opps_'+table+'[]','};')
    values = [[int(x,0) for x in s.split(',')] for s in re.findall(r'{ ([^{}\n]+?) }',data)]
    expected = [[r[k] for k in ('hz','level','acd','bw','bw_min','bw_max')] for r in (rows if table == 'legacy' else rows[:-1])
                if table == 'legacy' or r['hz']//1000000 not in (191,282,461)]
    assert values == expected,table
gmu = extract('gmu_opps_legacy[]','};')
assert [[int(a), int(b,16)] for a,b in re.findall(r'{ (\d+), (0x\w+) }',gmu)] == profile['gmu']
assert list(map(int,re.findall(r'\d+',extract('gpu_ddr_kbps[] = {','};')))) == profile['ddr_kbps']
c = """
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
static uint32_t NGPU, pandora_gpu_thermal_top, pandora_gpu_body_top;
""" + extract('struct gpu_opp {','struct gmu_opp {').replace('__attribute__((section("__DATA_CONST,__const")))','') + """
static const struct gpu_opp *gpu_opps;
static bool gov_to(unsigned *at, unsigned target, unsigned *votes) {
    assert(target && target < NGPU);
    *at = target;
    ++*votes;
    return true;
}
""" + ''.join(function(f) for f in ('wuji_gpu_ceiling','wuji_gpu_bandwidth','gpu_level_for','gpu_gov_cap')) + extract('#define GOV_LOOK_MS','/*') + """
int main(void) {
 unsigned cases=0;
 for(unsigned profile=0;profile<2;profile++) {
  gpu_opps=profile ? gpu_opps_kgsl : gpu_opps_legacy;
  NGPU=1+(profile?sizeof(gpu_opps_kgsl):sizeof(gpu_opps_legacy))/sizeof(*gpu_opps);
  for(unsigned i=1;i<NGPU;i++) for(unsigned bw=0;bw<=15;bw++){
   const struct gpu_opp *r=&gpu_opps[i-1];
   unsigned x=wuji_gpu_bandwidth(i,bw);
   assert(x>=r->bw_min && x<=r->bw_max);
   if(bw==r->bw) assert(x==bw);
  }
  for(unsigned mhz=0;mhz<=1300;mhz++){
   unsigned limit=(mhz<160||mhz>1300)?500:mhz;
   unsigned l=wuji_gpu_ceiling(mhz);
   assert(l>=1 && l<NGPU && gpu_opps[l-1].hz<=limit*1000000u);
   assert(l+1>=NGPU || gpu_opps[l].hz>limit*1000000u);
  }
  for(unsigned wuji_gov_top=1;wuji_gov_top<=wuji_gpu_ceiling(1050);wuji_gov_top++){
""" + extract('	const uint32_t top = wuji_gov_top','	uint32_t at = gpu_fixed_perf') + """
   for(unsigned a=0;a<NGPU;a++)for(unsigned b=0;b<NGPU;b++){
    pandora_gpu_thermal_top=a; pandora_gpu_body_top=b;
    unsigned cap=gpu_gov_cap(top);
    assert(cap && cap<=top && (!a||cap<=a) && (!b||cap<=b));
    for(unsigned before=1;before<NGPU;before++)for(unsigned stale=0;stale<NGPU;stale++)
    for(unsigned mode=0;mode<9;mode++){
     unsigned at=before,votes=0,frames=0;
     unsigned stuck=mode==0?GOV_STUCK_LOOKS:0,quiet=mode==3?GOV_IDLE_LOOKS:0;
     unsigned submitted_now=mode<=2?0:1,submitted=0,down_most=stale,down=mode==4?GOV_DOWN_LOOKS-1:0;
     bool all_done=mode==1,rested=mode==8;
     uint64_t ns=16000000,took_ns=mode==5?ns:0,longest_ns=mode==6?ns:0;
""" + extract('		bool ok = true;\n		if (stuck >= GOV_STUCK_LOOKS)', '		if (!ok)') + """
     assert(ok && at>=1 && at<=cap);
     if(mode==0)assert(at==MIN(cap,rest));
     if(mode==1)assert(at==MIN(before,cap));
     if(mode==2 || mode==5)assert(at==cap);
     if(mode==3 || mode==8)assert(at==MIN(cap,wake));
     (void)frames;
     cases++;
    }
   }
  }
 }
 printf("%u governor decisions passed\\n",cases);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp)/'test'
    subprocess.run(['cc','-std=c11','-x','c','-Wall','-Wextra','-Werror','-','-o',binary],input=c,text=True,check=True)
    subprocess.run([binary],check=True)
