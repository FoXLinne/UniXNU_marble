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

    // 3. Dual-horizon + 1000 ms debounce + smooth PWM12 target + brighten-only fast-break
    MarbleStockLightState st{};
    assert(marbleStockAdjust(&st, 0.0, 0.25, 100000) < 0.0);       // init
    assert(marbleStockAdjust(&st, 0.5, 0.25, 5000000) < 0.0);      // debounce starts
    assert(marbleStockAdjust(&st, 1.0, 0.25, 5000000) < 0.0);      // < 1.0s elapsed
    double v = marbleStockAdjust(&st, 1.6, 0.25, 5000000);         // >= 1.0s elapsed -> direct PWM12 target for EMA
    assert(v > 0.70 && v <= marbleStockTargetPwmSlider(5000000) + 1e-3);
    assert(marbleStockAdjust(&st, 2.0, 0.90, 5000000) < 0.0);      // manual drag up -> 15s hold
    assert(marbleStockAdjust(&st, 6.0, 0.90, 0) < 0.0);            // dark UI clamp must NOT break manual hold!
    assert(marbleStockAdjust(&st, 10.0, 0.90, 100000000) < 0.0);   // >=3x brighten breaks hold & arms debounce
    double v2 = marbleStockAdjust(&st, 11.2, 0.90, 100000000);     // fires after 1.0s debounce -> 1.0
    assert(near(v2, 1.0, 1e-3));
    // Verify indoor 100 lux uses real PWM12 (704/4095 ~ 0.172, not HBM-normalized 0.093)
    assert(near(marbleStockTargetPwmSlider(100000), 704.0 / 4095.0, 1e-3));

    puts("PASS stock ALS 108-point curve, OLED leakage interpolation, dual-horizon debounce and manual override");
}
