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
// 0..1 slider (for host diagnostics).
static inline double marbleStockTargetPwmSlider(int32_t luxMilli) {
    double s = (double)marbleStockTargetPwm12(luxMilli) / 4095.0;
    if (s < MARBLE_STOCK_MIN_SLIDER) s = MARBLE_STOCK_MIN_SLIDER;
    if (s > MARBLE_STOCK_MAX_SLIDER) s = MARBLE_STOCK_MAX_SLIDER;
    return s;
}

// Inverse of AppleARMBacklight's CoreBrightness marketing table
// (Lmin=2, Lmid=140, Lmax=1000 nits: 2..500 normal + 500..1000 HBM) so stock
// Marble factory nits (including >6000 lux HBM) hit exact panel luminance.
static inline double marbleStockNitsToCoreBrightnessSlider(double nits) {
    if (nits <= 2.0) return MARBLE_STOCK_MIN_SLIDER;
    double s;
    if (nits <= 140.0) {
        s = 0.5 * ((nits - 2.0) / 138.0);
    } else if (nits < 1000.0) {
        s = 0.5 + 0.5 * ((nits - 140.0) / 860.0);
    } else {
        s = 1.0;
    }
    if (s < MARBLE_STOCK_MIN_SLIDER) s = MARBLE_STOCK_MIN_SLIDER;
    if (s > MARBLE_STOCK_MAX_SLIDER) s = MARBLE_STOCK_MAX_SLIDER;
    return s;
}

static inline double marbleStockTargetCoreBrightnessSlider(int32_t luxMilli) {
    return marbleStockNitsToCoreBrightnessSlider(marbleStockTargetNits(luxMilli));
}

// Smooth hardware fade duration in ms for MarbleBacklight's 60 Hz cubic ramp.
static inline uint32_t marbleStockFadeMs(double fromSlider, double toSlider) {
    const double d = marbleAbs(toSlider - fromSlider);
    const double base = toSlider >= fromSlider ? 650.0 : 1050.0;
    const double span = toSlider >= fromSlider ? 750.0 : 1150.0;
    double ms = base + d * span;
    if (toSlider >= fromSlider) {
        if (ms < 600.0) ms = 600.0;
        if (ms > 1400.0) ms = 1400.0;
    } else {
        if (ms < 1000.0) ms = 1000.0;
        if (ms > 2200.0) ms = 2200.0;
    }
    return (uint32_t)(ms + 0.5);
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

// Per-channel RGB OLED leakage estimation using sampled CWB screen patch
// (745, 51) directly above the TCS3701 sensor, with linear HBM scaling above
// normal max (2047 = 500 nits, 4095 = 1000 nits). Falls back to white-screen
// approximation if CWB pixel sampling is unavailable.
static inline int32_t marbleStockEstimateAmbientLuxMilliRgb(double cRaw, double rRaw, double gRaw, double bRaw,
                                                          uint32_t panelLevel4095, int dcMode,
                                                          int havePatchRgb, uint8_t patchR, uint8_t patchG, uint8_t patchB) {
    (void)rRaw; (void)gRaw; (void)bRaw;
    if (cRaw < 0.0) cRaw = 0.0;
    double leakC = 0.0;
    if (havePatchRgb && !dcMode) {
        if (panelLevel4095 > 4u) {
            const float code = panelLevel4095 >= 2047u ? 2047.0f : (float)panelLevel4095;
            const double hbmScale = panelLevel4095 > 2047u ? ((double)panelLevel4095 / 2047.0) : 1.0;
            const double wR = ((double)patchR * (double)patchR) / 65025.0;
            const double wG = ((double)patchG * (double)patchG) / 65025.0;
            const double wB = ((double)patchB * (double)patchB) / 65025.0;
            const double lr = (double)marbleInterpLeakageChannel(kMarbleLeakOriR, KMARBLELEAKORIR_COUNT, code, 0u);
            const double lg = (double)marbleInterpLeakageChannel(kMarbleLeakOriG, KMARBLELEAKORIG_COUNT, code, 0u);
            const double lb = (double)marbleInterpLeakageChannel(kMarbleLeakOriB, KMARBLELEAKORIB_COUNT, code, 0u);
            leakC = (lr * wR + lg * wG + lb * wB) * hbmScale;
        }
    } else {
        const double norm = panelLevel4095 <= 4u ? 0.0
                          : (panelLevel4095 >= 2047u ? 1.0 : ((double)panelLevel4095 / 2047.0));
        const double hbmScale = panelLevel4095 > 2047u ? ((double)panelLevel4095 / 2047.0) : 1.0;
        const double code = 2047.0 * norm * marbleStockSqrt(norm);
        // Conservative 25% status-bar luma fallback when UBWC prevents direct
        // pixel readback so dark UI never over-subtracts and self-oscillates.
        leakC = marbleStockLeakageClear((uint32_t)(code + 0.5), dcMode) * hbmScale * 0.25;
    }
    const double netC = cRaw > leakC ? (cRaw - leakC) : 0.0;
    const double lux = netC / 19.0;
    const double milli = lux * 1000.0 + 0.5;
    if (milli <= 0.0) return 0;
    if (milli >= (double)INT32_MAX) return INT32_MAX;
    return (int32_t)milli;
}

static inline int32_t marbleStockEstimateAmbientLuxMilli(double cRaw, double rRaw, double gRaw, double bRaw,
                                                       uint32_t panelLevel4095, int dcMode) {
    return marbleStockEstimateAmbientLuxMilliRgb(cRaw, rRaw, gRaw, bRaw, panelLevel4095, dcMode, 0, 0, 0, 0);
}

static inline double marbleStockMedian3(double a, double b, double c) {
    if (a > b) { double t = a; a = b; b = t; }
    if (b > c) { double t = b; b = c; c = t; }
    if (a > b) { double t = a; a = b; b = t; }
    return b;
}

// Stock-grade filtered ALS policy:
// - Median-of-3 outlier rejection + dual-horizon EMA (0.6s short / 2.0s long)
// - Asymmetric hysteresis (+35%+4 lux brighten / -35%-2 lux darken)
// - Asymmetric debounce (1.0s brighten / 2.5s darken)
// - Post-fade optical settle lockout (fadeMs + 500 ms) prevents oscillation
// - Persistent user manual brightness offset for the wake session
typedef struct {
    double last, holdUntil, fadeUntil, appliedAt, lastTime;
    double shortLux, longLux, debounceSince;
    double userOffset;
    double medBuf[3];
    int32_t referenceLuxMilli;
    int initialized, debounceDir, hasUserOffset, medCount, medIdx, wakePending;
} MarbleStockLightState;

static inline double marbleStockAdjust(MarbleStockLightState *s, double time, double slider,
                                       int32_t luxMilli) {
    if (luxMilli < 0 || !(slider >= 0.0 && slider <= 1.0)) return -1.0;
    const double rawLux = (double)luxMilli / 1000.0;
    s->medBuf[s->medIdx] = rawLux;
    s->medIdx = (s->medIdx + 1) % 3;
    if (s->medCount < 3) ++s->medCount;
    const double lux = (s->medCount < 3)
        ? rawLux
        : marbleStockMedian3(s->medBuf[0], s->medBuf[1], s->medBuf[2]);

    if (!s->initialized) {
        s->initialized = 1;
        s->last = slider;
        s->appliedAt = s->lastTime = time;
        s->fadeUntil = 0.0;
        s->holdUntil = 0.0;
        s->shortLux = s->longLux = lux;
        s->userOffset = 0.0;
        s->hasUserOffset = 0;
        s->debounceDir = 0;
        const double wakeTarget = marbleStockTargetCoreBrightnessSlider(luxMilli);
        if (marbleAbs(wakeTarget - slider) >= 0.06) {
            s->wakePending = 1;
            s->debounceSince = time;
            s->referenceLuxMilli = -1;
        } else {
            s->wakePending = 0;
            s->referenceLuxMilli = luxMilli;
        }
        return -1.0;
    }

    double dt = time - s->lastTime;
    if (dt < 0.0) dt = 0.0;
    if (dt > 2.0) dt = 2.0;
    s->lastTime = time;
    const double aShort = dt >= 0.50 ? 1.0 : dt / 0.50;
    const double aLong  = dt >= 1.40 ? 1.0 : dt / 1.40;
    s->shortLux += (lux - s->shortLux) * aShort;
    s->longLux  += (lux - s->longLux) * aLong;

    // Detect manual slider drag immediately (even mid-fade) and anchor a
    // persistent user offset for the rest of this wake session.
    if (marbleAbs(slider - s->last) > 0.035) {
        const int32_t curMilli = (int32_t)(s->shortLux * 1000.0 + 0.5);
        const double baseTarget = marbleStockTargetCoreBrightnessSlider(curMilli);
        s->userOffset = slider - baseTarget;
        s->hasUserOffset = 1;
        s->last = slider;
        s->referenceLuxMilli = curMilli;
        s->holdUntil = time + 120.0;
        s->fadeUntil = 0.0;
        s->debounceDir = 0;
        s->wakePending = 0;
        return -1.0;
    }

    // Never re-trigger while our own hardware fade + TCS3701 optical window
    // are still settling.
    if (time < s->fadeUntil) {
        s->debounceDir = 0;
        return -1.0;
    }

    // Respect manual hold unless ambient light shifts dramatically after 5s.
    if (time < s->holdUntil) {
        const double refNow = s->referenceLuxMilli >= 0
            ? (double)s->referenceLuxMilli / 1000.0
            : s->shortLux;
        const int settled = (time >= s->holdUntil - 115.0);
        const int bigBrighten = (s->shortLux >= refNow * 3.0 + 40.0);
        const int bigDarken   = (refNow >= 40.0 && s->longLux <= refNow * 0.25);
        if (!(settled && (bigBrighten || bigDarken))) {
            s->debounceDir = 0;
            return -1.0;
        }
        s->holdUntil = time;
        s->userOffset *= 0.5;
    }

    // Initial wake adaptation when waking into a very different environment.
    if (s->wakePending) {
        if (time - s->debounceSince < 0.6) return -1.0;
        s->wakePending = 0;
        const int32_t wakeMilli = (int32_t)(s->shortLux * 1000.0 + 0.5);
        double target = marbleStockTargetCoreBrightnessSlider(wakeMilli);
        if (marbleAbs(target - slider) < 0.04) {
            s->referenceLuxMilli = wakeMilli;
            return -1.0;
        }
        const uint32_t fadeMs = marbleStockFadeMs(slider, target);
        s->last = target;
        s->appliedAt = time;
        s->fadeUntil = time + (double)fadeMs / 1000.0 + 0.5;
        s->referenceLuxMilli = wakeMilli;
        s->debounceDir = 0;
        return target;
    }

    const double refLux = s->referenceLuxMilli >= 0
        ? (double)s->referenceLuxMilli / 1000.0
        : s->shortLux;
    const int wantBrighten = (s->shortLux > refLux * 1.35 + 4.0) ||
                             (refLux < 2.0 && s->shortLux >= 5.0);
    const int wantDarken   = (s->longLux < refLux * 0.65 - 2.0) ||
                             (refLux >= 5.0 && s->longLux < 2.0);
    const int dir = wantBrighten ? 1 : (wantDarken ? -1 : 0);
    if (dir != s->debounceDir) {
        s->debounceDir = dir;
        s->debounceSince = time;
        return -1.0;
    }
    const double waitSec = dir > 0 ? 0.8 : 1.8;
    if (!dir || time - s->debounceSince < waitSec) return -1.0;

    const double effLux = dir > 0 ? s->shortLux : s->longLux;
    const int32_t effMilli = (int32_t)(effLux * 1000.0 + 0.5);
    double target = marbleStockTargetCoreBrightnessSlider(effMilli);
    if (s->hasUserOffset) {
        target += s->userOffset;
        if (target < MARBLE_STOCK_MIN_SLIDER) target = MARBLE_STOCK_MIN_SLIDER;
        if (target > MARBLE_STOCK_MAX_SLIDER) target = MARBLE_STOCK_MAX_SLIDER;
    }
    if (marbleAbs(target - slider) < 0.03) {
        s->referenceLuxMilli = effMilli;
        s->debounceDir = 0;
        return -1.0;
    }
    // Send converged final target once; MarbleBacklight executes the 60 Hz cubic fade.
    const uint32_t fadeMs = marbleStockFadeMs(slider, target);
    s->last = target;
    s->appliedAt = time;
    s->fadeUntil = time + (double)fadeMs / 1000.0 + 0.5;
    s->referenceLuxMilli = effMilli;
    s->debounceDir = 0;
    return target;
}
