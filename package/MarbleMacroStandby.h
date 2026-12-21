// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace MarbleMacroStandby {
// Only a build-time digest-verified, non-streaming table is accepted by the
// driver. The last page must be zero. Never touch the OTP or CSI receiver.
template<class Sensor>
bool apply(Sensor &sensor,const uint8_t *table,size_t bytes,volatile uint32_t *out) {
    out[0]=1;
    if (!table || bytes!=402 || table[398]!=0x3e || table[399] ||
        table[400]!=0xfe || table[401]) return false;
    for (size_t n=0;n<bytes;n+=2)
        if (table[n]==0x3e && table[n+1]) return false;
    out[0]=2;
    for (size_t n=0;n<bytes;n+=2) {
        if (!sensor.writeStandby(table[n],table[n+1])) return false;
        out[1]=uint32_t(n/2+1);
    }
    out[0]=3;
    uint8_t v=0;
    if (!sensor.readByte(0x3e,v)) return false;
    out[2]=v;
    if (v || !sensor.writeStandby(0xfe,1)) return false;
    out[0]=4;
    uint32_t dims=0;
    for (unsigned i=0;i<4;++i) {
        if (!sensor.readByte(uint8_t(0x95+i),v)) return false;
        dims=(dims<<8)|v;
    }
    out[3]=dims;
    out[0]=5;
    if (!sensor.writeStandby(0xfe,0) || dims!=((1200u<<16)|1600u)) return false;
    uint16_t check=0;
    if (!sensor.identify(check) || check!=0x02e0) return false;
    out[4]=check;
    out[0]=6;
    return true;
}
}
