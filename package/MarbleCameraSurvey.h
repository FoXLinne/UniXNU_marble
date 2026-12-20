// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Cape TLMM and GCC, offsets from marble-s-oss pinctrl-cape.h and gcc-waipio.c.
// No CAMCC, SE5, CCI or PMIC accesses. Clock votes are not ownership.
namespace MarbleCameraSurvey {
constexpr unsigned pins[]={11,206,207,114,115,100,128};
constexpr unsigned branches[]={0x36004,0x36020,0x27004,0x27008,0x33000,0x3300c,0x27610};
constexpr uint32_t voteMask=(1u<<15)|(15u<<6);
template<class ReadPin,class ReadGcc>
void snapshot(volatile uint32_t *out,ReadPin pin,ReadGcc gcc) {
    unsigned flags=0;
    for (unsigned i=0;i<7;++i) {
        const unsigned off=pins[i]*0x1000;
        out[2+i*2]=pin(off);
        out[3+i*2]=pin(off+4)&3;
    }
    for (unsigned i=0;i<7;++i) {
        const uint32_t b=gcc(branches[i]);
        out[16+i]=b;
        if ((b&(1u<<31))==0 && (b&1)) flags|=1u<<i;
    }
    out[23]=gcc(0x62008)&voteMask;
    if (out[23]==voteMask) flags|=1u<<7;
    if ((out[4]&0x23c)==4 && (out[6]&0x23c)==4 &&
        (out[5]&out[7]&1)) flags|=1u<<8;
    if (!(out[8]&0x23c) && !(out[10]&0x23c) &&
        !(out[12]&0x23c) && !(out[14]&0x23c)) flags|=1u<<9;
    out[1]=flags;
    out[0]=0x43414d01;
}
}
