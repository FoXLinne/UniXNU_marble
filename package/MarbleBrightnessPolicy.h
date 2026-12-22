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

// TCS3701 under OLED. A strong relative-light excursion may temporarily
// raise the slider, but the panel itself contributes to the reading. Never
// cascade increases, expose the signal as lux, or lower the user's baseline.
typedef struct {
    double base, last, holdUntil, since, applied, seen;
    uint32_t sequence;
    int initialized, boosted, direction;
} MarbleRelativeLight;
static inline double marbleRelativeAdjust(MarbleRelativeLight *s,double time,double slider,
                                          uint32_t sequence,uint32_t signal) {
    if (!sequence || sequence==s->sequence || signal>INT32_MAX || !(slider>=0 && slider<=1)) return -1;
    s->sequence=sequence;s->seen=time;
    if (!s->initialized) {
        s->initialized=1;s->base=s->last=slider;
    } else if (marbleAbs(slider-s->last)>0.035) {
        // Yield to a manual adjustment, another system owner, or a failed write.
        s->last=s->base=slider;s->boosted=s->direction=0;s->holdUntil=time+45;
        return -1;
    }
    if (time<s->holdUntil) {s->direction=0;return -1;}
    // Debug thresholds are in milli-units of the uncorrected second channel.
    // system29 measured 628..815 under direct light and 84..163 after removal.
    const int dir=s->boosted?(signal<300000?-1:0):(signal>500000?1:0);
    if (dir!=s->direction) {s->direction=dir;s->since=time;return -1;}
    if (!dir || time-s->since<1.4 || time-s->applied<1.4) return -1;
    double target=s->base;
    if (dir>0) {
        if (slider>=0.80) return -1;
        target=slider+0.12;
        if (target>0.84) target=0.84;
    }
    s->boosted=dir>0;s->direction=0;s->last=target;s->applied=time;
    return target;
}

// When updates stop, undo only an outstanding change we still own.
static inline double marbleRelativeExpire(MarbleRelativeLight *s,double time,double slider) {
    s->direction=0;
    if (!s->boosted || time-s->seen<6 || !(slider>=0 && slider<=1)) return -1;
    s->boosted=0;
    if (marbleAbs(slider-s->last)>0.035) {
        s->last=s->base=slider;s->holdUntil=time+45;return -1;
    }
    s->last=s->base;s->applied=time;
    return s->base;
}

#include "MarbleStockAlsData.h"

// Stock Xiaomi Marble 107/108-point lux -> nits curve from product_a.img
// ::/overlay/AospFrameworkResOverlay.apk (monotonically clamped).
static inline double marbleStockTargetNits(int32_t luxMilli) {
    if (luxMilli <= 0) return kMarbleStockNitsValues[0];
    const double lux = (double)luxMilli / 1000.0;
    if (lux <= (double)kMarbleStockLuxLevels[0]) return kMarbleStockNitsValues[0];
    for (uint32_t i = 1; i < MARBLE_STOCK_LUX_COUNT; ++i) {
        if (lux <= (double)kMarbleStockLuxLevels[i]) {
            const double x0 = (double)kMarbleStockLuxLevels[i - 1];
            const double x1 = (double)kMarbleStockLuxLevels[i];
            const double y0 = (double)kMarbleStockNitsValues[i];
            const double y1 = (double)kMarbleStockNitsValues[i + 1];
            return y0 + (y1 - y0) * ((lux - x0) / (x1 - x0));
        }
    }
    return kMarbleStockNitsValues[MARBLE_STOCK_VALUE_COUNT - 1];
}

static inline uint16_t marbleStockTargetPwm12(int32_t luxMilli) {
    if (luxMilli <= 0) return kMarbleStockPwm12Values[0];
    const double lux = (double)luxMilli / 1000.0;
    if (lux <= (double)kMarbleStockLuxLevels[0]) return kMarbleStockPwm12Values[0];
    for (uint32_t i = 1; i < MARBLE_STOCK_LUX_COUNT; ++i) {
        if (lux <= (double)kMarbleStockLuxLevels[i]) {
            const double x0 = (double)kMarbleStockLuxLevels[i - 1];
            const double x1 = (double)kMarbleStockLuxLevels[i];
            const double y0 = (double)kMarbleStockPwm12Values[i];
            const double y1 = (double)kMarbleStockPwm12Values[i + 1];
            const double v = y0 + (y1 - y0) * ((lux - x0) / (x1 - x0));
            return (uint16_t)(v + 0.5);
        }
    }
    return kMarbleStockPwm12Values[MARBLE_STOCK_VALUE_COUNT - 1];
}

// Convert nits to normalized slider via display_id_4630946370515662722.xml
// screenBrightnessMap: (2.0 nits -> 0.000854597, 500.0 -> 0.499938, 1000.0 -> 1.0).
static inline double marbleStockNitsToSlider(double nits) {
    const double v0 = 0.000854597, v1 = 0.499938, v2 = 1.0;
    if (nits <= 2.0) return v0;
    if (nits <= 500.0) return v0 + (v1 - v0) * ((nits - 2.0) / 498.0);
    if (nits >= 1000.0) return v2;
    return v1 + (v2 - v1) * ((nits - 500.0) / 500.0);
}

static inline double marbleStockTargetSlider(int32_t luxMilli) {
    return marbleStockNitsToSlider(marbleStockTargetNits(luxMilli));
}

// Convert stock Xiaomi Marble 12-bit hardware PWM curve directly to linear
// 0..1 slider (matches MarbleBacklight's linear 4..4095 DCS register scale,
// giving true factory indoor brightness: 100 lux -> 704/4095 = 0.172 instead
// of HBM-normalized 94/1000 = 0.093).
static inline double marbleStockTargetPwmSlider(int32_t luxMilli) {
    double s = (double)marbleStockTargetPwm12(luxMilli) / 4095.0;
    if (s < MARBLE_STOCK_MIN_SLIDER) s = MARBLE_STOCK_MIN_SLIDER;
    if (s > MARBLE_STOCK_MAX_SLIDER) s = MARBLE_STOCK_MAX_SLIDER;
    return s;
}

// White-screen single-variable OLED C-channel leakage approximation from
// vendor_a.img::/etc/sensors/config/lightSensorConfig.json.
// Full RGB leakage subtraction requires sampling CWB patch (745,51) R=18,34,47.
static inline double marbleStockLeakageClear(uint32_t panelCode2047, int dcMode) {
    const float code = panelCode2047 > 2047u ? 2047.0f : (float)panelCode2047;
    if (dcMode) {
        return (double)marbleInterpLeakageChannel(
            kMarbleLeakDcW, KMARBLELEAKDCW_COUNT, code, 0u);
    }
    return (double)marbleInterpLeakageChannel(
        kMarbleLeakOriW, KMARBLELEAKORIW_COUNT, code, 0u);
}

static inline double marbleStockSubtractLeakage(double rawClear, uint32_t panelCode2047, int dcMode) {
    const double net = rawClear - marbleStockLeakageClear(panelCode2047, dcMode);
    return net > 0.0 ? net : 0.0;
}

static inline double marbleStockSqrt(double x) {
    if (x <= 0.0) return 0.0;
    double g = x > 1.0 ? x * 0.5 : 1.0;
    for (unsigned i = 0; i < 8u; ++i) g = 0.5 * (g + x / g);
    return g;
}

// Convert live 12-bit OLED panel level (4..4095) and TCS3701 normalized C channel
// (from ambient_light_cal_strm) to estimated net ambient luxMilli.
// Validated on Marble system125b (i=74, 80, 83, 87, 90): gamma=1.5 keeps all 5
// real indoor/bright/covered points strictly positive while removing OLED leakage.
static inline int32_t marbleStockEstimateAmbientLuxMilli(double cRaw, double rRaw, double gRaw, double bRaw,
                                                       uint32_t panelLevel4095, int dcMode) {
    (void)rRaw; (void)gRaw; (void)bRaw;
    if (cRaw < 0.0) cRaw = 0.0;
    const double norm = panelLevel4095 <= 4u ? 0.0
                      : (panelLevel4095 >= 4095u ? 1.0 : ((double)panelLevel4095 / 4095.0));
    const double code = 2047.0 * norm * marbleStockSqrt(norm);
    const double leakC = marbleStockLeakageClear((uint32_t)(code + 0.5), dcMode);
    const double netC = cRaw > leakC ? (cRaw - leakC) : 0.0;
    const double lux = netC / 19.0;
    const double milli = lux * 1000.0 + 0.5;
    if (milli <= 0.0) return 0;
    if (milli >= (double)INT32_MAX) return INT32_MAX;
    return (int32_t)milli;
}

// Dual-horizon (1s short / 3s long) filtered stock ALS policy using Xiaomi's
// 1000 ms brighten/darken debounce and 107/108-point curve.
typedef struct {
    double last, holdUntil, appliedAt, lastTime;
    double shortLux, longLux, debounceSince;
    int32_t referenceLuxMilli;
    int initialized, debounceDir;
} MarbleStockLightState;

static inline double marbleStockAdjust(MarbleStockLightState *s, double time, double slider,
                                       int32_t luxMilli) {
    if (luxMilli < 0 || !(slider >= 0.0 && slider <= 1.0)) return -1.0;
    const double lux = (double)luxMilli / 1000.0;
    if (!s->initialized) {
        s->initialized = 1;
        s->last = slider;
        s->appliedAt = s->lastTime = time;
        s->shortLux = s->longLux = lux;
        s->referenceLuxMilli = luxMilli;
        s->debounceDir = 0;
        return -1.0;
    }
    double dt = time - s->lastTime;
    if (dt < 0.0) dt = 0.0;
    s->lastTime = time;
    const double aShort = dt >= 1.0 ? 1.0 : dt / ((double)MARBLE_STOCK_HORIZON_SHORT_MS / 1000.0);
    const double aLong  = dt >= 3.0 ? 1.0 : dt / ((double)MARBLE_STOCK_HORIZON_LONG_MS / 1000.0);
    s->shortLux += (lux - s->shortLux) * aShort;
    s->longLux  += (lux - s->longLux) * aLong;

    if (marbleAbs(slider - s->last) > 0.035) {
        s->last = slider;
        s->referenceLuxMilli = (int32_t)(s->shortLux * 1000.0 + 0.5);
        s->holdUntil = time + 15.0;
        s->debounceDir = 0;
        return -1.0;
    }
    if (time < s->holdUntil) {
        // Only break manual hold on a large ambient BRIGHTEN shift (>=3x after 3s).
        // Never fight a user who dragged the slider up while over a dark UI patch.
        const double refNow = (double)s->referenceLuxMilli / 1000.0;
        const int bigBrighten = (refNow >= 1.0 && s->shortLux >= refNow * 3.0);
        if (!(bigBrighten && time + 12.0 >= s->holdUntil)) {
            s->debounceDir = 0;
            return -1.0;
        }
        s->holdUntil = time;
    }
    const double refLux = (double)s->referenceLuxMilli / 1000.0;
    const double delta = s->shortLux - refLux;
    const double absDelta = marbleAbs(delta);
    const int deadband = (absDelta < 0.5) || (refLux > 0.0 && absDelta < refLux * 0.15);
    const int dir = deadband ? 0 : (delta > 0.0 ? 1 : -1);
    if (dir != s->debounceDir) {
        s->debounceDir = dir;
        s->debounceSince = time;
        return -1.0;
    }
    const double waitSec = (dir > 0
        ? (double)MARBLE_STOCK_BRIGHTEN_DEBOUNCE_MS
        : (double)MARBLE_STOCK_DARKEN_DEBOUNCE_MS) / 1000.0;
    if (!dir || time - s->debounceSince < waitSec || time - s->appliedAt < 0.25) return -1.0;

    const double effLux = dir > 0 ? s->shortLux : (s->longLux > s->shortLux ? s->longLux : s->shortLux);
    const int32_t effMilli = (int32_t)(effLux * 1000.0 + 0.5);
    double target = marbleStockTargetPwmSlider(effMilli);
    if (marbleAbs(target - slider) < 0.015) {
        s->referenceLuxMilli = effMilli;
        s->debounceDir = 0;
        return -1.0;
    }
    // Send final target directly so BackBoardServices / MarbleBacklight's 16 ms
    // ramp glides continuously instead of stepping in +0.12 / -0.09 staircases.
    s->last = target;
    s->appliedAt = time;
    s->referenceLuxMilli = effMilli;
    s->debounceDir = 0;
    return target;
}
