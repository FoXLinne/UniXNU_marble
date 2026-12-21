#include "../MarbleCameraHardware.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace MarbleCameraHardware;
    assert(kCamCc == 0x0ade0000ull && kCamCpas == 0x0ac13000ull);
    assert(kCci[0] == 0x0ac15000ull && kCci[1] == 0x0ac16000ull);
    assert(kCsiphy[0] == 0x0ace4000ull && kCsiphy[5] == 0x0acee000ull);
    assert(kCsidLite0 == kIfeLite0 && kCamSmmu == 0x15000000ull);
    assert(kCciRear == 0u && kCciFront == 0u && kCciMacro == 1u);
    puts("PASS marble DTS camera manifest: CAMCC/CPAS/CCI/CSIPHY/CSID/IFE/SMMU");
}
