// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "MarbleScanout.h"
#include "MarbleUbwcPolicy.h"

namespace MarbleUbwc {
// Pure ownership model, serialized by the presenter. The caller must hold a
// real descriptor reference for each retained token. A token is not an IOVA.
// Hardware programming and lifetime management stay outside the model.
class Companions {
    struct Entry {uint64_t sequence=0,token=0;};
    Entry slot[MarbleScanoutSlots]={};
    MarbleScanoutOwnership owner;
    uint64_t last=0;
    bool faulted=false;
public:
    enum class Action { Hold, Linear, Compressed };
    Companions()=default;
    Companions(const Companions&)=delete;
    Companions& operator=(const Companions&)=delete;
    bool retained(uint64_t token) const {
        if(!token)return false;
        for(const auto &e:slot)if(e.token==token)return true;
        return false;
    }
    Action submit(unsigned i,uint64_t sequence,bool linearReady,uint64_t token,
                  uint64_t producerSequence,const Surface &s,const Proof &p) {
        if(!sequence || sequence<=last || i>=MarbleScanoutSlots || !linearReady ||
           owner.pending<MarbleScanoutSlots || i==owner.shown)return Action::Hold;
        if(p.decoderErrors)faulted=true;
        const bool ok=!faulted && token && !retained(token) && sequence==producerSequence &&
            s.width==1080 && s.height==2400 && s.highestBankBit==16 &&
            p.decoderReadback==0x40000000 && select(s,p).layout==Layout::Ubwc;
        if(!owner.begin(i))return Action::Hold;
        slot[i]={sequence,ok?token:0};
        last=sequence;
        return ok?Action::Compressed:Action::Linear;
    }
    // Return the old token only after the matching hardware acknowledgement.
    bool latch(unsigned i,uint64_t sequence,uint64_t &release) {
        release=0;
        if(i>=MarbleScanoutSlots || owner.pending!=i || slot[i].sequence!=sequence)
            return false;
        const unsigned previous=owner.shown;
        if(!owner.latched(i))return false;
        if(previous<MarbleScanoutSlots){
            release=slot[previous].token;
            slot[previous]={};
        }
        return true;
    }
    // A missing acknowledgement cannot prove that the old descriptor is free.
    void decoderFault(){faulted=true;}
    bool disabled() const {return faulted;}
};
}
