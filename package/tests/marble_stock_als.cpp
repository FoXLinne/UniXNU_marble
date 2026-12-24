// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleBrightnessPolicy.h"
#include <cassert>
#include <cmath>
#include <cstdio>

static bool near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }

int main() {
    // 1. Stock 107/108-point curve monotonicity and endpoints
    assert(near(marbleStockTargetNits(0), 3.1));
    assert(near(marbleStockTargetNits(5000000), 500.0));
    assert(near(marbleStockTargetNits(100000000), 1000.0));
    double prevNits = 0.0;
    uint16_t prevPwm = 0;
    for (int32_t luxMilli = 0; luxMilli <= 100000000; luxMilli += 50000) {
        const double n = marbleStockTargetNits(luxMilli);
        const uint16_t p = marbleStockTargetPwm12(luxMilli);
        assert(n + 1e-6 >= prevNits);
        assert(p >= prevPwm);
        prevNits = n;
        prevPwm = p;
    }
    assert(near(marbleStockTargetSlider(0), marbleStockNitsToSlider(3.1)));
    assert(near(marbleStockTargetSlider(100000000), 1.0));
    assert(near(marbleStockNitsToSlider(500.0), 0.499938));

    // 2. Stock OLED white-screen leakage tables (normal PWM sns_tcs3701 + DC sns_tcs3720_fb)
    assert(near(marbleStockLeakageClear(0, 0), 0.0));
    assert(near(marbleStockLeakageClear(100, 0), 455.015));
    assert(near(marbleStockLeakageClear(2047, 0), 7605.258));
    assert(near(marbleStockLeakageClear(100, 1), 1639.5));
    assert(near(marbleStockLeakageClear(2047, 1), 30600.5));
    // Midpoint interpolation between 100 and 150
    assert(near(marbleStockLeakageClear(125, 0), (455.015 + 655.022) * 0.5, 0.1));
    assert(near(marbleStockLeakageClear(125, 1), (1639.5 + 2415.0) * 0.5, 0.1));
    assert(marbleStockSubtractLeakage(400.0, 100, 0) == 0.0);
    assert(near(marbleStockSubtractLeakage(1000.0, 100, 0), 544.985));
    assert(near(marbleStockSubtractLeakage(2000.0, 100, 1), 360.5));

    // 3. Stock-grade ALS policy: median-of-3, steady-light stability, fade lockout,
    //    hand-cover darken + uncover brighten, persistent manual offset, and HBM.
    MarbleStockLightState st{};
    const double s100 = marbleStockTargetCoreBrightnessSlider(100000); // ~0.333
    assert(marbleStockAdjust(&st, 0.0, s100, 100000) < 0.0);           // init matched to 100 lux

    // Steady indoor light with +-20% under-OLED noise & a single spike must NOT flicker!
    for (int i = 1; i <= 25; ++i) {
        int32_t noisy = (i == 10) ? 400000 : (100000 + ((i % 2) ? 18000 : -18000));
        assert(marbleStockAdjust(&st, 0.2 * i, s100, noisy) < 0.0);
    }

    // Brighten to 5000 lux: requires >=1.0s debounce, then settles in one smooth glide (~500 nits)
    double t = 6.0;
    assert(marbleStockAdjust(&st, t, s100, 5000000) < 0.0); t += 0.2;
    assert(marbleStockAdjust(&st, t, s100, 5000000) < 0.0); t += 0.2;
    assert(marbleStockAdjust(&st, t, s100, 5000000) < 0.0); t += 0.8;
    double v = -1.0;
    for (int i = 0; i < 10 && v < 0.0; ++i, t += 0.2)
        v = marbleStockAdjust(&st, t, s100, 5000000);
    assert(near(v, 0.5 + 0.5 * (500.0 - 140.0) / 860.0, 0.02));

    // Mid-fade lockout: no re-trigger while hardware fade + optical settle is active
    assert(marbleStockAdjust(&st, t + 0.5, v, 0) < 0.0);
    assert(marbleStockAdjust(&st, t + 1.0, v, 0) < 0.0);

    // Hand-cover darken: after fade settles, covering to 0 lux dims smoothly after ~2.5s debounce
    t += 3.0;
    double vDark = -1.0;
    for (int i = 0; i < 25 && vDark < 0.0; ++i, t += 0.2)
        vDark = marbleStockAdjust(&st, t, v, 0);
    assert(vDark >= MARBLE_STOCK_MIN_SLIDER && vDark < 0.15);

    // Uncover hand back to 100 lux: brightens smoothly back up
    t += 3.0;
    double vBack = -1.0;
    for (int i = 0; i < 15 && vBack < 0.0; ++i, t += 0.2)
        vBack = marbleStockAdjust(&st, t, vDark, 100000);
    assert(near(vBack, s100, 0.03));

    // Manual drag sticks in the same environment even past 2 minutes (persistent user offset!)
    t += 3.0;
    assert(marbleStockAdjust(&st, t, 0.65, 100000) < 0.0); // user drags up to 0.65
    for (int i = 1; i <= 20; ++i)
        assert(marbleStockAdjust(&st, t + i * 10.0, 0.65, 100000 + ((i % 2) ? 10000 : -10000)) < 0.0);

    // Huge ambient jump to 100000 lux (outdoor sun) adapts smoothly up to 1.0 HBM
    double tSun = t + 210.0;
    double vSun = -1.0;
    for (int i = 0; i < 20 && vSun < 0.0; ++i, tSun += 0.2)
        vSun = marbleStockAdjust(&st, tSun, 0.65, 100000000);
    assert(near(vSun, 1.0, 1e-3));

    // Verify indoor 100 lux (94 nits), bright 2000 lux (337 nits), and HBM 10000 lux (600 nits)
    assert(near(marbleStockTargetCoreBrightnessSlider(100000), 0.5 * (94.0 - 2.0) / 138.0, 1e-3));
    assert(near(marbleStockTargetCoreBrightnessSlider(2000000), 0.5 + 0.5 * (337.0 - 140.0) / 860.0, 1e-3));
    assert(near(marbleStockTargetCoreBrightnessSlider(10000000), 0.5 + 0.5 * (600.0 - 140.0) / 860.0, 1e-3));
    assert(marbleStockFadeMs(0.2, 0.6) >= 600 && marbleStockFadeMs(0.2, 0.6) <= 1400);
    assert(marbleStockFadeMs(0.6, 0.2) >= 1000 && marbleStockFadeMs(0.6, 0.2) <= 2200);
    // Verify CWB RGB pixel leakage subtraction: black patch removes 0 leakage, white patch removes full leakage
    assert(marbleStockEstimateAmbientLuxMilliRgb(1900.0, 0, 0, 0, 500, 0, 1, 0, 0, 0) == 100000);
    assert(marbleStockEstimateAmbientLuxMilliRgb(1900.0, 0, 0, 0, 500, 0, 1, 255, 255, 255) < 10000);
    // Verify UBWC fallback does NOT over-subtract and collapse a 40-lux room to 0 lux at level 381
    assert(marbleStockEstimateAmbientLuxMilliRgb(40.0 * 19.0, 0, 0, 0, 381, 0, 0, 0, 0, 0) >= 25000);
    // Keep legacy PWM12 helper verified
    assert(near(marbleStockTargetPwmSlider(100000), 704.0 / 4095.0, 1e-3));

    puts("PASS stock ALS 108-point curve, OLED leakage interpolation, dual-horizon debounce and manual override");
}
