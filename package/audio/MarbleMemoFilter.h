// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include "MarbleInputAbi.h"
namespace marble_input {
// 2nd-order Butterworth high-pass, fc=95 Hz. Bilinear transform with
// K=tan(pi*95/48000). Q30 coefficients, Q12 sample history. Integer-only
// recording path. No processing of playback or modem call graphs.
struct MemoFilter {
    static_assert(MARBLE_INPUT_RATE==48000u);
    int32_t x1=0,x2=0,y1=0,y2=0;
    int64_t residual=0;
    // Broad 8.55 kHz hiss in the 13b owner test, Q=2, -9 dB at center.
    // A peaking EQ preserves low-frequency speech and DC rejection.
    int32_t u1=0,u2=0,v1=0,v2=0;
    unsigned fade=0;
    void reset() { x1=x2=y1=y2=u1=u2=v1=v2=0;residual=0;fade=0; }
    int16_t next(int16_t sample) {
        constexpr int64_t scale=1LL<<30, limit=1LL<<29;
        const int32_t x=int32_t(sample)*4096;
        if (!fade) x1=x2=x;
        const int64_t acc=1064341580LL*(x-2LL*x1+x2)+2128600863LL*y1-1055023634LL*y2+residual;
        int64_t y=(acc+(scale>>1))>>30;
        residual=acc-y*scale;
        if (y>limit) y=limit;
        if (y< -limit) y= -limit;
        x2=x1;x1=x;y2=y1;y1=int32_t(y);
        const int64_t eq=883846113LL*y-680287838LL*u1+674983935LL*u2+680287838LL*v1-485088224LL*v2;
        u2=u1;u1=int32_t(y);
        y=(eq+(scale>>1))>>30;
        if (y>limit) y=limit;
        if (y< -limit) y= -limit;
        v2=v1;v1=int32_t(y);
        if (fade<240) y=y*++fade/240; // 5 ms ramp on a new recording
        y=(y+2048)>>12;
        return int16_t(y>32767?32767:y< -32768?-32768:y);
    }
};
}
