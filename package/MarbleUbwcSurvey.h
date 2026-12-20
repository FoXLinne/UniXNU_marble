// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace MarbleUbwcSurvey {
// Only in the existing live panel worker. Keep the last nine panel words
// separate from DSI timing data. Reject changes while sampling.
constexpr uint32_t tag=0x55425701;
constexpr unsigned offsets[]={0x58,0x144,0x150,0x154};
template<class Read> bool observe(uint32_t *out,Read read) {
    out[0]=0;
    for(unsigned pass=0;pass<2;++pass)
        for(unsigned i=0;i<4;++i) {
            const unsigned index=pass?3-i:i;
            out[1+4*pass+index]=read(offsets[index]);
        }
    for(unsigned i=0;i<4;++i)
        if(out[1+i]==UINT32_MAX || out[1+i]!=out[5+i])return false;
    if(!out[1])return false;
    out[0]=tag;
    return true;
}
}
