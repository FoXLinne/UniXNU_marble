// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "MarbleThermalPolicy.h"
namespace MarbleThermal {
// Reuse the existing worker only after four missed nominal windows.
// Do not act across suspend, display changes, or a reversed clock.
inline bool staleDecision(uint64_t now,uint64_t last,uint64_t period,
                          bool asleep,bool panelMatches,bool enabled) {
    return enabled && !asleep && panelMatches && period && now && (!last ||
           (now>last && (now-last)/period>=4));
}
inline int32_t decode(uint32_t raw) {
    if (!(raw & (1u<<21)) || raw==UINT32_MAX) return kNone;
    int32_t t=raw&4095;
    return (t>=2048 ? t-4096 : t)*100;
}
inline bool enabled(uint32_t ctrl,unsigned s) {
    return s<16 && ctrl!=UINT32_MAX && (ctrl&1) && (ctrl&(8u<<s));
}
inline int32_t hottest(const int32_t *v,unsigned first,unsigned last) {
    int32_t peak=kNone;
    for (unsigned s=first;s<=last;++s) if (v[s]>peak) peak=v[s];
    return peak;
}
// marble.dts cpu0..3, cpu4..6, cpu7, gpuss, cpuss, ddr, camera.
inline void groups(const int32_t v[2][16],int32_t out[7]) {
    out[0]=hottest(v[1],1,4); out[1]=hottest(v[0],5,10);
    out[2]=hottest(v[0],11,13); out[3]=hottest(v[0],14,15);
    out[4]=hottest(v[0],1,4); out[5]=v[1][9]; out[6]=hottest(v[1],14,15);
}
inline int32_t filtered(int32_t prev,int32_t now) {
    if (now==kNone || prev==kNone || now>=prev) return now;
    return prev-now>=kHysteresisMc ? now : prev;
}
// Single TSENS writer. Separate panel-on/off counts, no extra polling.
// Each set tracks unsteady/invalid, valid, below/equal/above the request,
// floor requests, floor requests exceeded, and the minimum state at floor.
inline void track(volatile uint32_t *a,unsigned request,unsigned running,bool stable,bool floor) {
    if(!stable || !request || !running) {++a[0];return;}
    ++a[1];
    ++a[running<request?2:running==request?3:4];
    if(!floor) return;
    ++a[5];
    if(running>request)++a[6];
    if(!a[7] || running<a[7])a[7]=running;
}
struct Lut {
    uint32_t khz[40];
    unsigned ceiling(unsigned target,unsigned floor,unsigned limit) const {
        if(target>=40 || !khz[target] || khz[target]<=limit) return target;
        unsigned best=floor;
        for(unsigned i=0;i<40;++i)
            if(khz[i]>khz[best] && khz[i]<=limit) best=i;
        return best;
    }
};
// Low byte = cached row+1. Upper bits = expiry in physical timer ticks.
inline unsigned apply(uint64_t vote,uint64_t now,unsigned target,const Lut &table) {
    const unsigned row=unsigned(vote&255)-1;
    return row<40 && target<40 && now<(vote>>8) && table.khz[row] &&
           table.khz[row]<table.khz[target] ? row : target;
}
}
extern "C" void marble_thermal_probe_start(uint64_t hz);
extern "C" void marble_thermal_sleep(bool asleep);
extern "C" void marble_thermal_display(bool on);
extern "C" void marble_thermal_recheck(bool panelOff);
extern "C" void marble_thermal_update(unsigned d,int32_t mc,int32_t cpuss,uint64_t expiry,bool panelOff);
extern "C" void marble_thermal_update_ex(unsigned d,int32_t mc,int32_t cpuss,int32_t pHotMc,
                                         bool memThermalActive,uint64_t expiry,bool panelOff);
