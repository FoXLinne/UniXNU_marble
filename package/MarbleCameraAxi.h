// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace MarbleCameraAxi {
// gcc-waipio camera branches use BRANCH_HALT_SKIP. Bit 31 is status,
// bit 1 belongs to HWCG. Only the bit 0 enable request is ours.
constexpr unsigned reg[]={0x36010,0x36018};
constexpr uint32_t cold=0x80000110u, status=0x80000000u, done=0x41584901;
inline bool requested(uint32_t v){return (v&~status)==0x111;}
template<class Io> class Lease {
    Io &io;
    unsigned held=0;
public:
    explicit Lease(Io &backend):io(backend){}
    Lease(const Lease&)=delete;
    Lease& operator=(const Lease&)=delete;
    bool enable(){
        if(held || !io.ready() || io.read(reg[0])!=cold || io.read(reg[1])!=cold)return false;
        for(unsigned i=0;i<2;++i){
            if(!io.ready() || io.read(reg[i])!=cold || (i && !requested(io.read(reg[0]))))return false;
            held=i+1;
            io.write(reg[i],cold|1u);
            if(!requested(io.read(reg[i])))return false;
        }
        return true;
    }
    bool restore(){
        while(held){
            const unsigned r=reg[held-1];
            const uint32_t v=io.read(r);
            if(requested(v))io.write(r,v&~1u);
            else if((v&~status)!=0x110)return false;
            // Require restoration of the full captured state, even though
            // the stock driver only checks the software request.
            unsigned n=0;
            while(io.read(r)!=cold){
                if(++n==100)return false;
                io.delayUs(1);
            }
            --held;
        }
        return true;
    }
};
}
