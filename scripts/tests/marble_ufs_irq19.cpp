// SPDX-License-Identifier: BSD-2-Clause-Patent
// Drive production ISR/wait against a simulated single-slot controller.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "TransferPoll.h"
static uint64_t marble_ufs_irq_stats[20]={1},now,delays,done,blocks,clears,wakes;
static uint32_t gOutstanding,db,is,ie,cfg,attached,masked,gSlotCount=1;
static struct {uint32_t bit;} gSlotGeom[1]={{1}};
static struct {int hc; bool poisoned,ready;} gHost={1,false,true};
using event_t=uintptr_t;
enum {kIOReturnSuccess,THREAD_WAITING,THREAD_UNINT,THREAD_AWAKENED,THREAD_TIMED_OUT,THREAD_CONTINUE_NULL,NSEC_PER_USEC=1000};
static uint32_t armcpu_gic_ready=0, armcpu_cpu_init_completed=0;
static bool gHostPanic=false,canBlock,refuse,attachFail,ieFail;
static unsigned inject;
static void (*handler)(void*);
static int armcpu_spi_attach(unsigned id,bool edge,void (*f)(void*),void*,uint32_t *c,uint64_t*) {
 assert(id==297&&!edge&&!ie);*c=cfg;if(attachFail)return 1;handler=f;attached++;return 0;
}
static void armcpu_spi_mask(unsigned id,bool m){assert(id==297&&m);masked++;}
static uint32_t read32(int,unsigned off){assert(off==0x58||off==0x20||off==0x24);return off==0x58?db:off==0x20?is:ie;}
static void hostWrite(unsigned off,uint32_t val){
 assert(val<=1);if(off==0x20){assert(val==1);is&=~val;}else{assert(off==0x24);ie=ieFail?0:val;}
}
static void marbleUfsPoll(){delays++;}
static void marbleUfsCountDone(){done++;}
static bool preemption_enabled(){return canBlock;}
static void complete(){db=0;is|=1;handler(nullptr);}
static void thread_wakeup(event_t e){assert(e==(uintptr_t)&marble_ufs_irq_stats[4]);wakes++;}
static int current_thread(){return 1;}
static void clear_wait(int,int){clears++;}
static int assert_wait_timeout(event_t e,int,unsigned us,int scale){
 assert(e==(uintptr_t)&marble_ufs_irq_stats[4]&&us==1000&&scale==1000);if(inject==1)complete();return refuse?0:THREAD_WAITING;
}
static int thread_block(int){
 blocks++;if(inject==2){complete();return THREAD_AWAKENED;}
 if(inject==3)db=0;
 return THREAD_TIMED_OUT;
}
static uint64_t mach_absolute_time(){return now;}
static void absolutetime_to_nanoseconds(uint64_t x,uint64_t*n){*n=x*1000;}
#include "MarbleUfsCompletion.h"
static void reset(){
 memset(marble_ufs_irq_stats,0,sizeof(marble_ufs_irq_stats));marble_ufs_irq_stats[0]=1;
 now=delays=done=blocks=clears=wakes=0;gOutstanding=db=is=ie=attached=masked=0;cfg=2;
 canBlock=true;refuse=attachFail=ieFail=false;handler=nullptr;inject=0;gHost.ready=true;gHost.poisoned=false;
}
static void enable(){
 reset();marbleUfsEnable();assert(ie==1&&attached==1&&ufsGet(Mode)==1&&hostInterruptMode());
 for(unsigned i=0;i<32;i++){
   assert(ufsGet(Mode)==1);db=gOutstanding=1;hostWaitCompletion(0,i,0);
   complete();gOutstanding=0;hostWaitDone(0);
 }
 assert(ufsGet(Mode)==2&&delays==32&&blocks==0&&wakes==0&&ufsGet(Signalled)==32);
}
struct TestPort {
 unsigned seen=0, remaining=5, ocs=15;
 unsigned doorbell(){seen=hostCompletionCount(0);return db;}
 unsigned interrupt(){return is;}
 unsigned completedOcs(){return ocs;}
 bool expired(){return remaining==0;}
 void delay(){assert(remaining);--remaining;hostWaitCompletion(0,seen,0);}
};
static void transferCases(){
 for(unsigned scenario=0;scenario<5;scenario++){
  enable();db=gOutstanding=1;TestPort p;UfsTransferPoll poll;
  switch(scenario){
   case 0:inject=2;p.ocs=0;break; // delivered completion
   case 1:inject=3;p.ocs=0;break; // lost IRQ with completed descriptor
   case 2:inject=2;break; // DB clear, OCS still unaccepted
   case 3:is=kUfsFatalStatus;break;
   case 4:break; // stuck controller
  }
  auto e=pollUfsTransfer(p,poll);
  if(scenario<2)assert(e==UfsTransferEnd::Completed&&poll.ocs==0&&poll.polls==2);
  else if(scenario==3)assert(e==UfsTransferEnd::Fatal&&!blocks);
  else assert(e==UfsTransferEnd::Timeout&&poll.ocs==15&&poll.polls==6);
  assert(!masked&&hostInterruptMode());
 }
}
static void deferredCases(){
 reset();hostWaitDone(0);assert(!attached&&ufsGet(Reason)==0);
 marbleUfsArm();hostWaitDone(0);assert(!attached&&ufsGet(Reason)==8);
 armcpu_gic_ready=1;hostWaitDone(0);assert(!attached);
 armcpu_cpu_init_completed=1;canBlock=false;hostWaitDone(0);assert(!attached);
 canBlock=true;gOutstanding=1;hostWaitDone(0);assert(!attached);
 gOutstanding=0;gHostPanic=true;hostWaitDone(0);assert(!attached);
 gHostPanic=false;hostWaitDone(0);assert(attached==1&&ufsGet(Mode)==1&&!ufsGet(Reason)&&!ufsGet(Observed));
 for(int i=0;i<32;i++){gOutstanding=1;complete();gOutstanding=0;hostWaitDone(0);}
 assert(attached==1&&ufsGet(Mode)==2&&!ufsGet(Reason));
 reset();marbleUfsArm();attachFail=true;hostWaitDone(0);assert(ufsGet(Reason)==2&&ufsGet(GicConfig)==1);
 attachFail=false;for(int i=0;i<200;i++)hostWaitDone(0);
 assert(!attached&&ufsGet(Reason)==2&&!hostInterruptMode());
}
int main(){
 deferredCases();
 transferCases();
 reset();db=1;marbleUfsEnable();assert(!attached&&!hostInterruptMode());
 reset();is=kUfsFatalStatus;marbleUfsEnable();assert(!attached);
 reset();gSlotCount=2;marbleUfsEnable();assert(!attached);gSlotCount=1;
 reset();attachFail=true;marbleUfsEnable();assert(!hostInterruptMode()&&!masked&&!ie);
 reset();cfg=6;marbleUfsEnable();assert(masked&&!ie&&ufsGet(Reason)==3);
 reset();ieFail=true;marbleUfsEnable();assert(masked&&!ie&&ufsGet(Reason)==4);
 reset();marbleUfsEnable();for(int i=0;i<128;i++)hostWaitDone(0);assert(masked&&!ie&&ufsGet(Reason)==6);
 enable();for(int i=0;i<8;i++)handler(nullptr);assert(masked&&!ie&&ufsGet(Reason)==5);
 enable();is=kUfsFatalStatus|1;db=gOutstanding=1;handler(nullptr);
 assert(is==kUfsFatalStatus&&!wakes);gOutstanding=0;complete();assert(!wakes);
 enable();canBlock=false;hostWaitCompletion(0,32,0);assert(delays==33&&!blocks);
 canBlock=true;refuse=true;hostWaitCompletion(0,32,0);assert(delays==34&&!blocks);
 refuse=false;gHostPanic=true;hostWaitCompletion(0,32,0);assert(delays==35&&!blocks&&!hostInterruptMode());gHostPanic=false;
 enable();db=gOutstanding=1;
 for(int i=0;i<50;i++)hostWaitCompletion(0,32,0);
 assert(ufsGet(Timeouts)==50&&ufsGet(Late)==0&&!masked&&blocks==50&&delays==32);
 inject=3;for(int i=0;i<4;i++){db=1;hostWaitCompletion(0,32,0);}
 assert(masked==1&&ufsGet(Reason)==7&&!ie&&!hostInterruptMode());
 hostWaitCompletion(0,32,0);assert(delays==33&&blocks==54);
 enable();ufsSet(Signalled,0xfffffffeu);gOutstanding=1;
 for(unsigned i=0;i<300000;i++){
   inject=i%3;db=1;auto seen=hostCompletionCount(0);if(!inject)complete();
   hostWaitCompletion(0,seen,0);assert(hostCompletionCount(0)==seen+1&&!db&&!is);
   now=i;hostWaitDone(0);
 }
 assert(wakes==300000&&blocks==100000&&clears==200000&&ufsGet(Woken)==100000);
 assert(ufsGet(Slow)==299000&&ufsGet(VerySlow)==290000&&ufsGet(MaxUs)==299999);
 assert(ufsGet(Mode)==2&&ufsGet(Races)==200000&&ufsGet(Signalled)==0xfffffffeull+300000);
 puts("PASS: deferred registration, 300k completion races, generation wrap, long command, IRQ loss, refusal, panic, configuration and W1C isolation");
}
