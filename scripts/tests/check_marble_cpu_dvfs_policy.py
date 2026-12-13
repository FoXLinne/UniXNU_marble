from pathlib import Path
import subprocess

repo = Path(__file__).resolve().parents[2]
out = repo.parents[1] / 'outputs/UniXNU_marble/ios18-port/power-v62-ios18/host-tests/cpu-dvfs-policy'
out.mkdir(parents=True, exist_ok=True)

source = r'''#include "MarbleCpuIdlePolicy.h"
#include <cassert>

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

    // 2. Instant step-up: 35% jumps low -> mid on first sample; 70% jumps mid -> peak on first sample.
    assert(p.updateDomain(0, 35));
    assert(p.tier(0) == 1);
    assert(p.updateDomain(0, 70));
    assert(p.tier(0) == 2);

    // 3. Direct jump low -> peak on heavy burst (>=65%).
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
    // Any spike >= 30% or elevated domain immediately restores L3 to max.
    assert(p.updateActiveL3(35));
    assert(!p.l3Mid());

    // 6. Idle policy sanity.
    MarbleCpuIdlePolicy idle;
    idle.configure(0xff & ~(1u << 3)); // 7 XNU cores (CPU 3 is firmware USB)
    assert(!idle.owns(3) && idle.owns(0) && idle.owns(7));
    assert(idle.domain(0) == 0 && idle.domain(4) == 1 && idle.domain(7) == 2);
    assert(idle.change(7, true));
    assert(idle.active(2) == 0);
    assert(idle.change(7, false));
    assert(idle.active(2) == (1u << 7));
    return 0;
}
'''

(out / 'test.cpp').write_text(source)
subprocess.run([
    'xcrun', 'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
    '-fsanitize=address,undefined', '-I', str(repo / 'package'),
    str(out / 'test.cpp'), '-o', str(out / 'test')
], check=True)
subprocess.run([str(out / 'test')], check=True)
print('PASS: MarbleCpuDvfsPolicy + MarbleCpuIdlePolicy host test (ASan/UBSan)')
