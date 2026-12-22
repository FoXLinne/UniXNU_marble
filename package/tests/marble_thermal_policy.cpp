#include "../MarbleThermalPolicy.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace MarbleThermal;
    static_assert(kTsensController[0] == 0x0c263000ull && kTsensController[1] == 0x0c265000ull, "SM7475 map");
    static_assert(kTsensCalibration[0] == 0x0c222000ull && kTsensCalibration[1] == 0x0c223000ull, "SM7475 calibration map");
    assert(linearCap(0, kNone, kNone, 0) == 100);
    assert(linearCap(0, 75000, kNone, 0) == 100);
    assert(linearCap(0, 81500, kNone, 0) == 78);
    assert(linearCap(0, 88000, kNone, 0) == 55);
    assert(linearCap(1, 78000, kNone, 0) == 100);
    assert(linearCap(1, 90000, kNone, 0) == 55);
    assert(linearCap(2, 90000, kNone, 0) == 55);
    assert(linearCap(1, 70000, 84000, 0) < 100);
    assert(linearCap(0, 70000, 70000, 3) == 50);
    assert(capKHz(0, 2016000, 768000, 88000, kNone, 0) == 1108800);
    assert(capKHz(0, 2016000, 1500000, 88000, kNone, 0) == 1500000);
    assert(domainLinearCap(0, 70000, kNone, 82000, false, 0) == 75);
    assert(domainLinearCap(0, 70000, kNone, 86000, false, 0) == 65);
    assert(domainLinearCap(1, 70000, kNone, 86000, false, 0) == 100);
    bool memActive = false;
    memThermalUpdate(&memActive, 84900); assert(!memActive);
    memThermalUpdate(&memActive, 85000); assert(memActive);
    memThermalUpdate(&memActive, 80000); assert(memActive);
    memThermalUpdate(&memActive, 79900); assert(!memActive);
    memThermalUpdate(&memActive, 86000); assert(memActive);
    assert(domainLinearCap(0, 70000, kNone, kNone, memActive, 0) == 66);
    assert(domainLinearCap(1, 70000, kNone, kNone, memActive, 0) == 80);
    assert(capKHzWithContext(0, 2016000, 1500000, 70000, kNone, 86000, memActive, 0) == 1500000);
    memThermalUpdate(&memActive, kNone); assert(!memActive);
    assert(gpuCap(8, 85000, 0) == 8);
    assert(gpuCap(8, 95000, 0) == 1);
    assert(gpuCap(8, kNone, 4) == 1);
    puts("PASS SM7475 two-controller layout, <95C thermal ceilings, E-shed, DDR hysteresis and E-cluster floor");
}
