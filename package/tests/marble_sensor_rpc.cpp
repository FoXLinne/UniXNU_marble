// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleSensorRpc.h"
#include <initializer_list>
#include "../xigua/XiguaFastrpcQueue.h"
#include <cassert>
#include <cstdio>
using namespace MarbleSensorRpc;
int main() {
    uint8_t stage[Page]={}, msg[40]={};
    Layout l={};
    for (unsigned session:{1u,2u}) for(bool domain:{false,true}) {
        unsigned seq=0;
        for(auto op:{Attach,Init,Next,Open,Register}) {
            assert(prepare(op,session,++seq,domain,77,stage,l,msg));
            const bool listener=op==Init || op==Next;
            assert(get64(msg+8)==context(seq,listener?1:0,2));
            assert(get64(msg+24)==((uint64_t(session)<<32)|(kIova+listener*Page)));
            assert(l.cpu_virtual==uint32_t(l.dsp_dma));
            for(unsigned i=0;i<l.count;i++) if(l.length[i])
                assert(get64(stage+16*i)==l.cpu_virtual+l.offset[i]);
            assert(get64(msg+32)==Page && metadata_intact(stage,Page,l));
            assert(l.used_bytes<=Page && get32(msg)==(op==Attach?0u:Client));
            if(op==Attach) assert(get32(msg+16)==1 && get32(stage+l.offset[0])==Client);
            if(op==Init) assert(get32(msg+16)==(domain?7u:3u));
            if(op==Open) assert(l.length[2]==8 && get32(stage+l.offset[0])==l.length[1]);
            if(op==Next) assert(l.length[2]==16 && l.length[3]==2048 && get32(stage+l.offset[0]+12)==2048);
            if(op==Register) assert(get32(msg+16)==77);
            uint8_t response[24]={};
            put64(response,l.context);put32(response+20,2);put32(response+12,1);
            Result r={};
            assert(reply(response,24,l.context,r)==Reply::Early);
            assert(reply(response,24,context(seq+1,1,2),r)==Reply::Foreign);
            put32(response+12,0);
            assert(reply(response,24,l.context,r)==Reply::Final);
            if(l.count){stage[0]^=1;assert(!metadata_intact(stage,Page,l));}
        }
    }
    for(unsigned id:{0u,3u,4u,0x541u}) assert(!prepare(Attach,id,1,true,0,stage,l,msg));
    assert(!prepare(Register,1,1,true,0,stage,l,msg));
    assert(!prepare(Attach,1,0,true,0,stage,l,msg));
    assert(!prepare(Request,1,1,true,0,stage,l,msg));
    assert(prepare(Capabilities,1,1,true,0,stage,l,msg));
    assert(get64(msg+8)==0x10000 && !get32(msg) && get32(msg+16)==2 && get32(msg+20)==0x10100);
    assert(l.offset[0]==640 && l.offset[1]==768 && get32(stage+640)==255 && l.length[1]==1020);
    for(unsigned i=0;i<255;i++) assert(get32(stage+768+4*i)==CapabilityMarker);
    for (unsigned t=0;t<2;t++) {
        assert(prepare(Attach,1,2,true,0,stage,l,msg,t));
        assert(get64(msg+8)==0x20002 && l.offset[0]==(t?2048u:640u) && get32(stage+l.offset[0])==101);
        assert(get32(msg+4)==101 && get64(stage)==kIova+l.offset[0] && metadata_intact(stage,Page,l));
        if(t) assert(!get32(stage+640));
    }
    assert(!prepare(Attach,1,5,true,0,stage,l,msg,2));
    puts("PASS stock DSP capability packet, sensor attach offsets, session isolation and metadata");
}
