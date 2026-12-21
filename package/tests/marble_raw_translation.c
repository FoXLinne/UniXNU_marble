// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the single SMR and bank with the system53 hardware identity.
#include "../MarbleAppsSmmu.h"
#include "../MarbleMacroBuffer.h"
#include "ArmSmmu4KProgram.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>
static uint32_t regs[MARBLE_APPS_SMMU_SIZE/4];
static uint64_t tables[2048];
static uint32_t rd(void *p,uint32_t o){assert(!(o&3) && o<sizeof(regs));return ((uint32_t*)p)[o/4];}
static void wr(void *p,uint32_t o,uint32_t v){
    assert(!(o&3) && o<sizeof(regs));
    if(o==0x81058)return; // W1C fault status, initially empty
    ((uint32_t*)p)[o/4]=v;
}
static int r32(void*p,size_t o,uint32_t*v){*v=rd(p,o);return 0;}
static int w32(void*p,size_t o,uint32_t v){wr(p,o,v);return 0;}
static int r64(void*p,size_t o,uint64_t*v){*v=rd(p,o)|((uint64_t)rd(p,o+4)<<32);return 0;}
static int w64(void*p,size_t o,uint64_t v){wr(p,o,v);wr(p,o+4,v>>32);return 0;}
static int barrier(void *p){(void)p;return 0;}
int main(void) {
    regs[0]=0x260406;regs[8]=0x4c017e71;regs[9]=0x6000004b;regs[10]=0x5111;
    regs[0x800/4]=0x80001801;regs[0xc00/4]=3;
    const struct marble_apps_smmu_io bus={regs,rd,wr};
    const ArmSmmu4KIo hw={regs,sizeof(regs),r32,r64,w32,w64,barrier};
    const uint16_t sid=0x800,mask=0x460;
    struct marble_apps_smmu_domain dom;
    regs[(128+1)*1024]=0x20; // disabled does not require zero on cold entry
    assert(!marble_apps_smmu_pick(&bus,&sid,&mask,1,&dom));
    assert(dom.bank==1 && dom.pages==128 && dom.slots[0]==1);
    struct MarbleRawPlan plan;
    assert(marble_raw_plan(&plan,0x1000000,0x883000000ull,0x24c000,0x88324c000ull,2000));
    ArmSmmu4KResult t;
    assert(!ArmSmmu4KBuild(&plan.config,&plan.range,1,tables,4,&t));
    ArmSmmu4KContextConfig ctx={.lower=&plan.config,.lower_tables=&t,.id0=dom.id0,.id2=dom.id2,.asid=dom.asid};
    ArmSmmu4KProgramResult result;
    assert(!ArmSmmu4KProgramDisabledContext(&hw,dom.bank,&ctx,100000,&result));
    assert(result.enabled && result.tlb_synchronized);
    assert(!ArmSmmu4KObserveOwnedContext(&hw,dom.bank,&ctx,&result));
    assert(!marble_apps_smmu_route(&bus,&dom));
    assert(regs[0x804/4]==0x84600800 && regs[0xc04/4]==1);
    marble_apps_smmu_unroute(&bus,&dom);
    assert(!regs[0x804/4] && regs[0xc04/4]==0x20000);
    assert(!ArmSmmu4KDisableOwnedContext(&hw,dom.bank,&ctx,100000,&result));
    assert(result.disabled_verified && result.tlb_synchronized);
    assert(regs[0x800/4]==0x80001801 && regs[0xc00/4]==3);
    assert(rd(regs,0x1004)==0x1f300 && rd(regs,0x1804)==1);
    struct marble_apps_smmu_domain next;
    assert(!marble_apps_smmu_pick(&bus,&sid,&mask,1,&next) && next.bank!=dom.bank);
    uint64_t prev=result.readback.ttbr0;
    assert(!marble_apps_smmu_pick_owned(&bus,dom.bank,prev,&sid,&mask,1,&next) && next.bank==dom.bank);
    assert(marble_apps_smmu_pick_owned(&bus,dom.bank,prev^0x1000,&sid,&mask,1,&next));
    assert(rd(regs,0x1004)==0x1f300 && rd(regs,0x1804)==1);
    puts("PASS simulated system53 SMMU identity, translated RAW10, enable, observe, SMR, unroute, TLB and disable");
}
