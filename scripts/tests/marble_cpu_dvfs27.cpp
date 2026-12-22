#include "MarbleCpuIdlePolicy.h"
#include <cassert>
#include <initializer_list>

int main() {
    MarbleCpuDvfsPolicy p;
    assert(p.tier(0) == 2 && p.tier(1) == 2 && p.tier(2) == 2);
    assert(p.anyElevated() && !p.l3Mid());

    // 1. Steady idle (<20%) drops peak -> mid after 4 samples, then mid -> low after 4 more.
    for (int i = 0; i < 3; ++i) {
        assert(!p.updateDomain(0, 10));
        assert(p.tier(0) == 2);
    }
    assert(p.updateDomain(0, 10));
    assert(p.tier(0) == 1);
    for (int i = 0; i < 3; ++i) {
        assert(!p.updateDomain(0, 10));
        assert(p.tier(0) == 1);
    }
    assert(p.updateDomain(0, 10));
    assert(p.tier(0) == 0);

    // 2. Instant step-up: 35% jumps low -> mid. A moderate 70% window stays
    // at mid, while an 80% window is the peak trigger.
    assert(p.updateDomain(0, 35));
    assert(p.tier(0) == 1);
    assert(!p.updateDomain(0, 70));
    assert(p.tier(0) == 1);
    assert(p.updateDomain(0, 80));
    assert(p.tier(0) == 2);

    // 3. Direct jump low -> peak on heavy burst (>=80%).
    p.reset(0);
    assert(p.tier(1) == 0);
    assert(p.updateDomain(1, 80));
    assert(p.tier(1) == 2);

    // 4. Sustained 50% gaming load stays at peak without dropping.
    for (int i = 0; i < 20; ++i) {
        assert(!p.updateDomain(1, 50));
        assert(p.tier(1) == 2);
    }

    // 5. Active L3 only drops to mid when ALL 3 domains are at low (tier 0) and overall busiest < 20% for 4 samples.
    p.reset(0);
    assert(!p.anyElevated());
    for (int i = 0; i < 3; ++i) {
        assert(!p.updateActiveL3(10));
        assert(!p.l3Mid());
    }
    assert(p.updateActiveL3(10));
    assert(p.l3Mid());
    // A moderate window keeps the midpoint. A heavy window restores max.
    assert(!p.updateActiveL3(35));
    assert(p.l3Mid());
    assert(p.updateActiveL3(55));
    assert(!p.l3Mid());

    // 6. Idle policy sanity.
    MarbleCpuIdlePolicy idle;

    assert(!idle.owns(1) && idle.owns(3) && idle.owns(0) && idle.owns(7));
    assert(idle.domain(0) == 0 && idle.domain(4) == 1 && idle.domain(7) == 2);
    assert(idle.change(7, true).vote == 0);
    assert(idle.active(2) == 0);
    assert(idle.change(7, false).vote == 1);
    assert(idle.active(2) == (1u << 7));
    assert(idle.active(0)==0x0d && idle.active(1)==0x70 && idle.active(2)==0x80);
    for (unsigned c : {0u,2u,3u,4u,5u,6u,7u}) idle.change(c,true);
    assert(idle.allIdle());
    MarbleL3IdlePolicy l;
    for(int i=0;i<3;++i) assert(!l.update(false,10));
    assert(l.update(false,10));
    assert(!l.update(false,35));
    // 20,000 callbacks per second must not generate 20,000 L3 changes.
    uint64_t last = 0;
    unsigned samples = 0;
    for (uint64_t us = 1; us <= 1000000; us += 50) {
        if (!marbleActiveSampleDue(us,last,16000)) continue;
        last = us;
        ++samples;
    }
    assert(samples == 63);
    assert(!marbleActiveSampleDue(last,last,16000));
    assert(!marbleActiveSampleDue(last+15999,last,16000));
    assert(marbleActiveSampleDue(last+16000,last,16000));
    assert(marbleActiveSampleDue(100,UINT64_MAX-16000,16000));
    p.reset();
    for (unsigned step=0;step<11;++step) {
        for (unsigned d=0;d<3;++d) p.updateDomain(d,0);
        p.updateActiveL3(0);
    }
    assert(p.l3Mid() && !p.anyElevated());
    assert(p.updateDomain(1,85));
    assert(p.updateActiveL3(85) && !p.l3Mid());
    return 0;
}

