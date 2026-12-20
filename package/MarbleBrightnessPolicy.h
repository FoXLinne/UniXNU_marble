// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
static inline double marbleAbs(double x) {return x<0?-x:x;}
static inline double marbleTarget(int32_t luxMilli) {
    const int32_t lux[]={0,5000,25000,100000,400000,1500000,10000000};
    const double value[]={0.10,0.14,0.22,0.34,0.48,0.65,0.86};
    for (unsigned i=1;i<7;++i) if(luxMilli<=lux[i])
        return value[i-1]+(value[i]-value[i-1])*(luxMilli-lux[i-1])/(lux[i]-lux[i-1]);
    return value[6];
}
typedef struct {double last,holdUntil,appliedAt;int32_t reference;int initialized;} MarbleLightState;
static inline double marbleAdjust(MarbleLightState *s,double time,double slider,int32_t lux) {
    if (lux<0 || !(slider>=0 && slider<=1)) return -1;
    if (!s->initialized) {
        s->initialized=1;s->last=slider;s->reference=lux;s->appliedAt=time;
        return -1;
    }
    // A manual slider change owns this wake cycle. Ignore tiny rounding errors.
    if (marbleAbs(slider-s->last)>0.035) {
        s->last=slider;s->reference=lux;s->holdUntil=time+45;return -1;
    }
    if (time<s->holdUntil || time-s->appliedAt<1.4) return -1;
    double delta=marbleAbs((double)lux-s->reference);
    // A first ALS reading is often zero while the phone is in a dark room.
    // Keep a small absolute deadband for that case so ordinary indoor light
    // can take ownership of the slider, while retaining the relative filter
    // for an already-established ambient level.
    if (delta<100 || (s->reference && delta<s->reference*0.25)) return -1;
    double target=marbleTarget(lux);
    double step=target-slider;
    if(marbleAbs(step)<0.04) {s->reference=lux;return -1;}
    if (step>0.12) step=0.12;
    if (step< -0.09) step=-0.09;
    s->last=slider+step;s->appliedAt=time;
    if (marbleAbs(target-s->last)<0.04) s->reference=lux;
    return s->last;
}
