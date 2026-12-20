#include "../MarbleRefreshPolicy.h"
#include <cassert>
#include <cstdio>
int main(){
    using namespace MarbleRefresh;
    static_assert(transition(4832,120) && transition(2432,60),"checked timings");
    static_assert(!transition(3228,120) && !transition(0,60) && !transition(4832,90),"guard");
    Policy p{};
    assert(!p.next(true,60,120,5,75000,3200,true));
    assert(p.next(true,60,120,22,75000,3200,true)==120);
    assert(!p.next(true,120,120,50,84000,3200,true));
    assert(p.next(true,120,120,84,87000,3200,true)==60);
    assert(!p.next(true,60,120,110,83000,3200,true));
    assert(p.next(true,60,120,140,79900,3200,true)==120);
    for(int i=0;i<3;i++)assert(!p.next(true,120,120,140,70000,3300,true));
    assert(p.next(true,120,120,140,70000,3300,true)==60);
    assert(!p.next(false,60,120,200,70000,3300,true));
    assert(!p.next(true,60,120,201,70000,3300,true));
    assert(!p.next(true,60,60,222,70000,3300,true));
    assert(p.next(true,120,120,244,77000,4000,true)==60);
    assert(!p.next(true,60,120,266,77000,3900,true));
    assert(p.next(true,120,120,288,77000,3300,false)==60);
    assert(!p.next(true,90,120,310,77000,3300,true));
    puts("PASS M16T 60/120 physical timing guards, activity, sleep, heat, invalid telemetry and hysteresis");
}
