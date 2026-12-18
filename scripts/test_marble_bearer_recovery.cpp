#include "MarbleBearerRecovery.h"
#include <cassert>
#include <cstdio>
int main() {
    constexpr uint64_t a=0x100000202ULL,b=0x300000202ULL;
    assert(marbleBearerGeneration(2,a,a,0,0,0,0));
    assert(marbleBearerGeneration(2,a,b,0,1,3,5000));
    assert(!marbleBearerGeneration(2,a,b,0,0,3,5000));
    assert(!marbleBearerGeneration(2,a,b,0,1,1,5000));
    assert(!marbleBearerGeneration(2,a,b,0,1,3,4999));
    assert(!marbleBearerGeneration(1,a,b,0,1,3,5000));
    assert(!marbleBearerGeneration(2,b,a,0,1,3,5000));
    puts("PASS bearer generation, stale cookie, wrong DDS, activation and stability");
}
