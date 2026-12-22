#include "MarbleCpuIdlePolicy.h"
#include <cassert>
#include <cstdint>
int main() {
    MarbleBackgroundPolicy p;
    for (unsigned d=0;d<3;++d) {
        assert(!p.light(d));
        for (int i=0;i<3;++i) assert(!p.update(d,19));
        assert(!p.update(d,20));
        for (int i=0;i<3;++i) assert(!p.update(d,0));
        assert(p.update(d,0) && p.light(d));
        for (unsigned i=20;i<35;++i) assert(!p.update(d,i) && p.light(d));
        assert(p.update(d,35) && !p.light(d));
        assert(!p.update(d,100));
    }
    assert(!p.update(3,1) && !p.light(3));
    for (int i=0;i<4;++i) p.update(1,5);
    assert(p.light(1) && !p.light(0) && !p.light(2));
    p.reset();
    assert(!p.light(1));
    MarbleTouchBudget hint;
    hint.reset(5);
    assert(!hint.update(5,0,80));
    assert(hint.update(6,1,80) && hint.active());
    assert(!hint.update(6,80,80));
    assert(!hint.update(12,80,80));
    assert(!hint.update(12,159,80));
    assert(hint.update(12,160,80) && !hint.active());
    hint.reset(UINT32_MAX);
    assert(hint.update(0,UINT64_MAX-60,80));
    assert(!hint.update(0,18,80));
    assert(hint.update(0,19,80));
    hint.reset(123);
    assert(!hint.active() && !hint.update(123,12345,80));
    return 0;
}
