#!/usr/bin/env python3
"""Exercise the actual ArmCpu snapshot, L3 accounting and UFS wait calls on the host."""
from pathlib import Path
import subprocess,os
root=Path(__file__).resolve().parents[2]
out=Path(os.environ['B'])/'port18/tests'
out.mkdir(exist_ok=True,parents=True)
arm=(root/'ios27/sources/ArmCpu/ArmCpu.cpp').read_text()
ufs=(root/'package/MarbleUfs.cpp').read_text()
def section(s,a,b):
 return s[s.index(a):s.index(b,s.index(a))]
source=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "MarbleResidency.h"
#define ARMCPU_SMP_SLOTS 8
#define ARMCPU_SPI_SLOTS 24
#define MARBLE_IOS27 1
static uint64_t marble_ufs_poll_stats[2],waits;
static void IODelay(unsigned us){assert(us==2);++waits;}
static uint32_t gIdleLatencyNs,armcpu_cpu_init_completed=1,armcpu_spi_unhandled,armcpu_irq_long_drains,armcpu_irq_drain_most,armcpu_core_timer[8],armcpu_core_sgi[8];
'''
source+=section(arm,'struct ArmCpuCoreStats {','static uint64_t gCounterHz')
source+=section(arm,'struct ArmCpuSpi {','static uint64_t gBootAffinity')
source+=section(arm,'static bool spiDispatch (','extern "C" {')
source+=section(arm,'extern "C" bool armcpu_wake_snapshot','// One text row of the statistics')
source+=section(ufs,'static void marbleUfsPoll()', '#ifdef MARBLE_IOS27\nstatic uint32_t hostCompletionCount')
source+=r'''
int main() {
 uint32_t out[210]={};out[208]=0x12345678;
 assert(!armcpu_wake_snapshot(out,208));
 gStats=true;gCoreSeen=255;
 assert(!armcpu_wake_snapshot(nullptr,208) && !armcpu_wake_snapshot(out,207));
 for(unsigned i=0;i<8;++i) {
   gCore[i].wokenBy[0]=100+i;gCore[i].wokenBy[3]=i;
   gCore[i].idlePeriods[1]=0xffffffffU-i;
   armcpu_core_sgi[i]=77+i;gCore[i].deviceInterrupts=i;
 }
 for(unsigned count=0;count<=24;++count) {
  gSpiUsed=count;
  for(unsigned i=0;i<count;++i) {
   gSpi[i].id=165+i;gSpi[i].count=50+i;gSpiFirstWake[i]=10+i;
  }
  assert(armcpu_wake_snapshot(out,208));
  assert(out[7]==count && out[208]==0x12345678);
  for(unsigned i=0;i<8;++i) {
   auto r=out+8+16*i;assert(r[0]==100+i && r[3]==i && r[5]==0xffffffffU-i && r[9]==77+i && r[10]==i);
  }
  for(unsigned i=0;i<count;++i) {
   auto r=out+136+3*i;assert(r[0]==165+i && r[1]==50+i && r[2]==10+i);
  }
 }
 gSpi[23].id=165;assert(armcpu_wake_snapshot(out,208));assert(out[7]==23 && out[205]==0);
 gSpi[0].handler=gSpi[23].handler=[](void *){};
 gSpiRoutes[165]=(1u<<23)|1;
 assert(spiDispatch(165,true) && spiDispatch(165,false));
 assert(!spiDispatch(32,true) && !spiDispatch(1024,true));
 assert(armcpu_wake_snapshot(out,208) && out[137]==52 && out[138]==11 && out[7]==23);
 MarbleResidency l;uint64_t check[4]={},t=7,r[5]={};unsigned state=3;
 l.start(t,state);
 for(unsigned i=0;i<1000000;++i){
   uint64_t dt=(i*977u)%65537u+1;t+=dt;check[state]+=dt;
   l.read(t,r);assert(r[4]==i);
   for(unsigned j=0;j<4;j++)assert(r[j]==check[j]);
   state=(state+1)%4;l.change(t,state);l.read(t,r);
   assert(r[0]+r[1]+r[2]+r[3]==t-7 && r[4]==i+1);
   marbleUfsPoll();if(i%4==0)marbleUfsCountDone();
 }
 assert(marble_ufs_poll_stats[0]==1000000 && waits==1000000 && marble_ufs_poll_stats[1]==250000);
 puts("PASS ArmCpu snapshot 0..24 unique lines, shared line, bounds, per-core schema, 1M L3 intervals and unchanged 2us UFS waits");
}
'''
(out/'test.cpp').write_text(source)
subprocess.run(['xcrun','clang++','-std=c++17','-fsanitize=address,undefined','-Wall','-Wextra','-Werror','-Wno-unused-variable','-I',str(root/'package'),str(out/'test.cpp'),'-o',str(out/'test')],check=True)
subprocess.run([str(out/'test')],check=True)
