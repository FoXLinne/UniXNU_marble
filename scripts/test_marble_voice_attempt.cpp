// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host-only protocol fixtures, never attached to QRTR or a live modem.
#include <cassert>
#include <cstdio>
#include <cstring>
#include "MarbleVoiceAttempt.h"
#include "MarbleVoicePickup.h"
using namespace marble_call;
struct Fixture {
    Attempt a={};
    Readiness live={5,22,true,true,true,true,true};
    XiguaVoiceCallTable table={};
    uint8_t dest[12]={'+','1','2','0','2','5','5','5','0','1','0','0'};
    uint8_t out[32]={};
    unsigned now=300;
    unsigned dial(int count=0,unsigned age=1) {
        return a.begin(live,table,count,age,10,now,dest,sizeof dest,out,sizeof out);
    }
    void state(unsigned call=6,unsigned value=1,unsigned direction=1) {
        uint32_t list[]={call,value,direction};
        assert(xigua_voice_calls_snapshot(table,list,1));
        a.observe(live,table,1,now);
    }
    bool ack(unsigned id=6,unsigned op=0x20,unsigned txn=10,unsigned err=0) {
        uint8_t p[]={2,uint8_t(txn),0,uint8_t(op),0,11,0,2,4,0,uint8_t(err!=0),0,uint8_t(err),0,16,1,0,uint8_t(id)};
        return a.response(live,p,sizeof p,now);
    }
    unsigned stop(bool force=true) {return a.finish(live,table,1,now,force,11,out,sizeof out);}
};
static void pickup() {
    for (unsigned k=0;k<13;++k) {
        Fixture f;
        Pickup a={};
        if (k==1) f.now=UINT32_MAX-300;
        auto list=[&](unsigned state,unsigned id=6,bool indication=true) {
            f.state(id,state,2);a.observe(f.live,f.table,1,f.now,indication);
        };
        auto answer=[&](unsigned token) {
            return a.request(f.live,f.table,1,token,f.now,8,f.out,sizeof f.out);
        };
        auto stop=[&](bool manual=false) {
            return a.poll(f.live,f.table,1,f.now,manual,9,f.out,sizeof f.out);
        };
        auto ack=[&](unsigned op,unsigned token,unsigned id=6) {
            uint8_t p[]={2,uint8_t(token),0,uint8_t(op),0,11,0,2,4,0,0,0,0,0,16,1,0,uint8_t(id)};
            return a.response(f.live,p,sizeof p,f.now);
        };
        assert(!answer(1));
        list(2,6,false);
        assert(!a.offer() && !answer(1));
        list(2);
        const auto ticket=a.offer();
        assert(ticket && !answer(0) && !answer(ticket+1));
        if (k==2) {list(9);list(2);assert(a.offer()!=ticket && !answer(ticket));continue;}
        if (k==3) {++f.live.generation;assert(!answer(ticket));continue;}
        if (k==4) {f.now+=40001;assert(!answer(ticket));continue;}
        if (k==5) {a.observe(f.live,f.table,2,f.now,true);assert(!answer(ticket));continue;}
        if (k==6) {f.state(6,2,1);assert(!answer(ticket));continue;}
        assert(answer(ticket)==11 && f.out[3]==0x22 && f.out[10]==6 && !answer(ticket));
        if (k==7) {assert(!ack(0x22,8,7) && a.phase==Pickup::Uncertain && !stop(true));continue;}
        if (k==8) {f.now+=4000;assert(!stop() && a.phase==Pickup::Uncertain);continue;}
        assert(!ack(0x22,4) && !stop(true));
        if (k==1) list(3);
        assert(ack(0x22,8));
        if (k!=1) list(3);
        assert(a.phase==Pickup::Connected && a.ack && a.active && !stop());
        if (k==9) {list(3,7);assert(!stop(true) && a.phase==Pickup::Uncertain);continue;}
        if (k==10) {list(8);assert(!stop(true) && !a.terminal);list(9);assert(a.terminal);continue;}
        if (k==11) {++f.live.binding;assert(!stop(true) && a.phase==Pickup::Uncertain);continue;}
        if (k==12) {a.observe(f.live,f.table,0,f.now,true);assert(a.empty && a.phase==Pickup::Ended);continue;}
        f.now+=21999;assert(!stop());
        if (!k) ++f.now;
        assert(stop(k==1)==11 && f.out[3]==0x21 && f.out[10]==6 && !stop(true));
        assert(ack(0x21,9) && a.phase==Pickup::Confirming);
        list(8);list(9);
        assert(a.phase==Pickup::Ended && a.terminal && !stop(true) && !answer(ticket));
        assert(!a.next(f.live,f.table,1,true));
        f.state(6,2,2); // modem reused its call ID after confirmed termination
        assert(!a.next(f.live,f.table,1,false) && !a.next(f.live,f.table,2,true));
        assert(a.next(f.live,f.table,1,true));
        auto denied=f.live;denied.registered=false;
        assert(!a.next(denied,f.table,1,true));
        a={};list(2);
        const unsigned second=a.offer();
        assert(second && second!=ticket && !answer(ticket) && !stop(true));
        assert(a.request(f.live,f.table,1,second,f.now,12,f.out,sizeof f.out)==11);
        assert(!ack(0x22,8) && !ack(0x21,9) && !a.ack && !stop(true));
        assert(ack(0x22,12));list(3);assert(a.phase==Pickup::Connected);
        list(9);assert(a.phase==Pickup::Ended);
    }
}
int main() {
    pickup();
    {
        Fixture f;f.live.rxReady=f.live.txReady=false;
        auto service=[&](int count,bool unknown,unsigned age=1) {
            return f.a.service(f.live,f.table,count,unknown,age,10,f.now,f.out,sizeof f.out);
        };
        assert(!f.dial() && !service(1,true) && !service(-1,false) && !service(-1,true,2001));
        assert(service(-1,true)==15 && !memcmp(f.out+10,"10000",5) && !service(-1,true));
        f.state();assert(f.ack());f.state(6,3);
        assert(!f.stop(false));f.now+=6000;assert(f.stop(false)==11 && f.out[10]==6);
        f.state(6,9);assert(f.a.phase==Attempt::Ended && !service(0,false));
    }
    for (unsigned i=0;i<2;++i) {
        Fixture f;
        if (i) f.now=UINT32_MAX-500;
        assert(!f.dial(-1) && !f.dial(1) && !f.dial(0,2001) && f.dial()==22 && !f.dial());
        assert(f.out[3]==0x20 && f.out[7]==1 && !memcmp(f.out+10,f.dest,sizeof f.dest));
        if (i) f.state();
        assert(!f.ack(6,0x20,7) && !f.stop() && f.ack() && !f.ack());
        f.state();f.now+=900;f.state(6,3);
        assert(f.a.phase==Attempt::Owned && !f.stop(false));
        f.now+=5999;assert(!f.stop(false));++f.now;
        assert(f.stop(false)==11 && f.out[3]==0x21 && f.out[10]==6 && !f.stop());
        assert(f.ack(6,0x21,11) && !f.stop() && f.a.phase==Attempt::Confirming);
        f.state(6,9);assert(f.a.phase==Attempt::Ended && !f.dial() && !f.stop());
    }
    for (unsigned i=0;i<10;++i) {
        Fixture f;assert(f.dial());
        switch (i) {
            case 0:f.state(6,2,2);break;
            case 1:f.state(7);assert(!f.ack());break;
            case 2:f.now+=4000;assert(!f.ack());break;
            case 3:assert(f.ack(6,0x20,10,17));break;
            case 4:assert(!f.ack(0));break;
            case 5:assert(f.ack());f.state();++f.live.generation;break;
            case 6:assert(f.ack());f.state();++f.live.binding;break;
            case 7:assert(f.ack());f.state();f.a.observe(f.live,f.table,2,f.now);break;
            case 8:assert(f.ack());f.state();xigua_voice_calls_reset(f.table);f.state();break;
            case 9:assert(f.ack());f.now+=4001;break;
        }
        assert(!f.stop() && !f.dial() && (f.a.phase==Attempt::Uncertain || f.a.phase==Attempt::Rejected));
    }
    Fixture f;
    f.live.txReady=false;assert(!f.dial());f.live.txReady=true;
    f.dest[4]='*';assert(!f.dial());f.dest[4]='2';
    assert(f.dial() && f.ack());f.state();f.live.rxReady=false;
    assert(f.stop(false)==11 && !f.stop());
    f.now+=4001;assert(!f.stop() && f.a.phase==Attempt::Uncertain);
    puts("PASS manual incoming/outgoing ownership, expiry, ID reuse, peer changes and no retry");
}
