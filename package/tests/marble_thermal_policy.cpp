#include "../MarbleThermalPolicy.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace MarbleThermal;
    static_assert(kTsensController[0] == 0x0c263000ull && kTsensController[1] == 0x0c265000ull, "SM7475 map");
    static_assert(kTsensCalibration[0] == 0x0c222000ull && kTsensCalibration[1] == 0x0c223000ull, "SM7475 calibration map");
    assert(linearCap(0, kNone, kNone, 0) == 100);
    assert(linearCap(0, 85000, kNone, 0) == 100);
    assert(linearCap(0, 90000, kNone, 0) == 78);
    assert(linearCap(0, 95000, kNone, 0) == 55);
    assert(linearCap(1, 100000, kNone, 0) == 55);
    assert(linearCap(1, 70000, 92000, 0) < 100);
    assert(linearCap(0, 70000, 70000, 3) == 50);
    assert(capKHz(0, 2016000, 768000, 95000, kNone, 0) == 1108800);
    assert(capKHz(0, 2016000, 1500000, 95000, kNone, 0) == 1500000);
    assert(gpuCap(8, 85000, 0) == 8);
    assert(gpuCap(8, 95000, 0) == 1);
    assert(gpuCap(8, kNone, 4) == 1);
    puts("PASS SM7475 two-controller layout, hysteretic CPU/GPU thermal ceilings and E-cluster floor");
}
