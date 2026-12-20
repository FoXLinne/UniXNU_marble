// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "MarbleMotionPolicy.h"
#include "MarbleBrightnessPolicy.h"
#include <cassert>
#include <cstdio>
using namespace MarbleMotion;
int main(){
    Policy p;
    for(unsigned t=0;t<400;t+=20) assert(!p.input(t,0,980,100,true,false));
    assert(p.orientation==1);
    for(unsigned t=400;t<550;t+=20) p.input(t,985,0,100,true,false);
    assert(p.orientation==1);
    for(unsigned t=550;t<950;t+=20) p.input(t,-940,10,100,true,false);
    assert(p.orientation==4);
    for(unsigned t=950;t<1350;t+=20) p.input(t,940,10,100,true,false);
    assert(p.orientation==3);
    for(unsigned t=1350;t<1700;t+=20) p.input(t,0,0,1000,true,false);
    assert(p.orientation==3);
    puts("PASS orientation: stable portrait, both landscape directions, flat hold and chatter");
    unsigned raises=0;
    for(unsigned t=2000;t<4200;t+=20) raises+=p.input(t,0,0,1000,false,false);
    for(unsigned t=4200;t<4600;t+=20) raises+=p.input(t,50,791,600,false,false);
    assert(raises==1);
    for(unsigned t=9000;t<11000;t+=20) raises+=p.input(t,0,0,1000,false,true);
    for(unsigned t=11000;t<11600;t+=20) raises+=p.input(t,100,790,560,false,false);
    assert(raises==1);
    puts("PASS raise: rest-to-view, no duplicate wake, covered and stationary suppression");
    Policy desk;
    unsigned deskRaises=0;
    for(unsigned t=0;t<900;t+=20) deskRaises+=desk.input(t,-6,635,764,false,false);
    for(unsigned t=900;t<1300;t+=20) deskRaises+=desk.input(t,-6,635,764,false,false);
    for(unsigned t=1300;t<1700;t+=20) deskRaises+=desk.input(t,20,860,500,false,false);
    assert(deskRaises==1);
    puts("PASS raise: arbitrary stable desk pose arms and wakes after gravity change");
    Proximity q;
    assert(!q.update(10,false,true));assert(!q.update(20,true,true));
    assert(!q.update(100,true,true));assert(q.update(120,true,true));
    assert(q.update(125,true,false));assert(q.update(275,true,false));
    assert(!q.update(285,true,false));assert(!q.update(400,true,true));assert(q.update(600,true,true));
    assert(!q.update(601,false,true));
    puts("PASS proximity: receiver gate, debounce, far and hangup restore");
    MarbleLightState l={};
    assert(marbleAdjust(&l,0,.36,3000)<0);
    assert(marbleAdjust(&l,3,.36,3100)<0);
    double step=marbleAdjust(&l,5,.36,1000000);
    assert(step>.36 && step<=.48);
    assert(marbleAdjust(&l,6,step,1000000)<0);
    assert(marbleAdjust(&l,7,.20,1000000)<0);
    assert(marbleAdjust(&l,36,.20,0)<0);
    assert(marbleAdjust(&l,54,.20,0)<.20 && l.last>=.1);
    assert(marbleTarget(0)>=.1 && marbleTarget(2147483647)<=.86);
    MarbleLightState dark={};
    assert(marbleAdjust(&dark,0,.36,0)<0);
    double indoor=marbleAdjust(&dark,2,.36,500);
    assert(indoor>=.27 && indoor<.36);
    puts("PASS light: dark floor, bright ceiling, hysteresis, slew and manual override");
    MarbleRelativeLight a={};
    assert(marbleRelativeAdjust(&a,0,.36,1,815000)<0);
    assert(marbleRelativeAdjust(&a,2,.36,1,815000)<0); // repeated snapshot
    assert(marbleRelativeAdjust(&a,2,.36,2,628450)==.48);
    assert(marbleRelativeAdjust(&a,4,.48,3,2050000)<0); // no feedback staircase
    assert(marbleRelativeAdjust(&a,6,.48,4,300000)<0);
    assert(marbleRelativeAdjust(&a,8,.48,5,84420)<0);
    assert(marbleRelativeAdjust(&a,10,.48,6,161370)==.36);
    assert(marbleRelativeAdjust(&a,12,.36,7,815000)<0);
    assert(marbleRelativeAdjust(&a,14,.36,8,815000)==.48);
    assert(marbleRelativeAdjust(&a,16,.27,9,84420)<0 && !a.boosted);
    assert(marbleRelativeAdjust(&a,58,.27,10,815000)<0);
    assert(marbleRelativeAdjust(&a,61,.27,11,815000)<0);
    assert(marbleRelativeAdjust(&a,63,.27,12,815000)==.39);
    assert(marbleRelativeExpire(&a,66,.39)<0);
    MarbleRelativeLight changed=a;
    assert(marbleRelativeExpire(&changed,70,.55)<0 && !changed.boosted);
    assert(marbleRelativeExpire(&a,70,.39)==.27);
    assert(marbleRelativeExpire(&a,72,.27)<0);
    MarbleRelativeLight limit={};
    assert(marbleRelativeAdjust(&limit,0,.79,1,600000)<0);
    assert(marbleRelativeAdjust(&limit,2,.79,2,600000)==.84);
    assert(marbleRelativeAdjust(&limit,4,.84,3,0)<0);
    assert(marbleRelativeAdjust(&limit,6,.84,4,0)==.79);
    puts("PASS relative light: initial glare, deduplication, hysteresis, restore, manual override and cap");
    RadioIdle r;
    for(int i=0;i<127;++i)assert(r.delay(true,false,false)==2);
    assert(r.delay(true,false,false)==8);
    assert(r.delay(true,false,true)==2);
    assert(r.delay(true,true,false)==2);
    assert(r.delay(false,false,false)==10);
    puts("PASS radio: guarded backoff, immediate return on activity, screen on and early boot");
}
