// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace MarbleReceiverSurvey {
// Cape Lucid OLE PLL0, CSI1 timer, PHY1 and IFE Lite. CAMCC only.
// The caller holds the existing MCLK0 lease after successful standby.
constexpr unsigned offsets[]={
    0,4,0x10,0x14,0x18,
    0x1511c,0x15120,0x13048,0x13018,0x13044,0x1303c,0x13020,
    0x11050,0x15108,0x13004,0x13028,0x131dc,0
};
constexpr uint32_t marker=0x43524301;
static_assert(sizeof(offsets)/sizeof(offsets[0])==18,"camera diagnostic capacity");
template<class Read> void snapshot(volatile uint32_t *out, Read read) {
    out[0]=0;
    if ((read(0x131dc)&0x80000003u)!=0x80000000u ||
        (read(0x15018)&0x80000001u)!=1u) return;
    for(unsigned i=0;i<18;++i) out[1+i]=read(offsets[i]);
    if((out[17]&0x80000003u)==0x80000000u && out[1]==out[18] &&
       out[1]!=UINT32_MAX) out[0]=marker;
}
}
