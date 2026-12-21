// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>

// Serialized by the camera service lock. DMA and the consumer run outside
// that lock. Never hand out the write target or re-arm a held frame.
namespace MarbleFrameQueue {
enum class State:uint8_t { Free, Writing, Ready, Reading, Quarantined };
struct Frame {
    uint64_t ticket,sequence,pts;
    unsigned lens,index,bytes,stride;
};
class Queue {
    struct Entry {State state;Frame frame;};
    Entry slots[3]={};
    uint64_t ticket=0,sequence=0,lastPTS=0;
    unsigned size=0,pitch=0,lens=4;
    bool streaming=false,failed=false;
    bool check(const Frame &f,State state) const {
        return f.index<3 && slots[f.index].state==state && f.ticket &&
            slots[f.index].frame.ticket==f.ticket && f.lens==slots[f.index].frame.lens;
    }
public:
    bool drained() const {
        for(const auto &s:slots)if(s.state!=State::Free)return false;
        return true;
    }
    bool start(unsigned n){
        constexpr unsigned strides[]={2400,2880,2064,2000},rows[]={1080,1296,928,1200};
        if(streaming || failed || !drained() || n>=4)return false;
        pitch=strides[n];size=pitch*rows[n];lens=n;streaming=true;
        return true;
    }
    bool acquireWriter(Frame &out){
        if(!streaming || failed || ticket==UINT64_MAX)return false;
        for(const auto &s:slots)if(s.state==State::Writing)return false;
        unsigned pick=3;
        for(unsigned i=0;i<3;++i){
            const auto &s=slots[i];
            if(s.state==State::Free){pick=i;break;}
            if(s.state==State::Ready && (pick==3 || s.frame.sequence<slots[pick].frame.sequence))pick=i;
        }
        if(pick==3)return false;
        out={++ticket,0,0,lens,pick,size,pitch};
        slots[pick]={State::Writing,out};
        return true;
    }
    bool finish(const Frame &f,bool hardwareIdle,bool completed,uint64_t pts,unsigned written){
        if(!check(f,State::Writing))return false;
        auto &s=slots[f.index];
        if(!hardwareIdle){s.state=State::Quarantined;failed=true;stop();return false;}
        if(!streaming || !completed || pts<=lastPTS || written!=size || sequence==UINT64_MAX){
            s.state=State::Free;return false;
        }
        s.frame.sequence=++sequence;s.frame.pts=lastPTS=pts;s.state=State::Ready;
        return true;
    }
    bool acquireLatest(Frame &out){
        if(!streaming || failed)return false;
        unsigned pick=3;
        for(unsigned i=0;i<3;++i){
            auto &s=slots[i];
            if(s.state==State::Ready && (pick==3 || s.frame.sequence>slots[pick].frame.sequence))pick=i;
        }
        if(pick==3)return false;
        slots[pick].state=State::Reading;out=slots[pick].frame;
        // Preview should never display a stale frame after a newer one.
        for(auto &s:slots)if(s.state==State::Ready)s.state=State::Free;
        return true;
    }
    bool release(const Frame &f){
        if(!check(f,State::Reading))return false;
        slots[f.index].state=State::Free;return true;
    }
    void stop(){
        streaming=false;
        for(auto &s:slots)if(s.state==State::Ready)s.state=State::Free;
    }
};
}
