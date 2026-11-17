#!/usr/bin/env python3
"""Exercise the actual IOSurface cleanup deadline with retained-sleep offsets."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HARNESS = r"""
#include <assert.h>
#include <stdint.h>
static uint64_t continuous;
uint64_t mach_continuous_time(void) { return continuous; }
void clock_interval_to_absolutetime_interval(uint32_t interval, uint32_t scale, uint64_t *out)
{ *out = (uint64_t)interval * scale; }
void native_marble_iosurface_cleanup_deadline(uint32_t, uint32_t, uint64_t *);
int main(void)
{
    uint64_t deadline;
    const uint64_t budget = 125000000;
    const uint64_t sleeps[] = {0, 1000000000, 3600000000000};
    for (unsigned n = 0; n < 3; ++n) {
        const uint64_t absolute = 10000000000;
        continuous = absolute + sleeps[n];
        native_marble_iosurface_cleanup_deadline(125, 1000000, &deadline);
        assert(deadline - continuous == budget);
        unsigned pending = 128;
        uint64_t now = continuous;
        while (pending && now < deadline) { --pending; now += 1000; }
        assert(pending == 0);
        if (sleeps[n]) assert(continuous >= absolute + budget);
    }
    continuous = UINT64_MAX - 10;
    native_marble_iosurface_cleanup_deadline(125, 1000000, &deadline);
    assert(deadline == UINT64_MAX);
    continuous = 42;
    native_marble_iosurface_cleanup_deadline(0, 1000000, &deadline);
    assert(deadline == 42);
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix='marble-surface-clock-') as directory:
    base = Path(directory)
    harness = base / 'check.c'
    harness.write_text(HARNESS)
    binary = base / 'check'
    subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    str(ROOT / 'package/MarbleSurfaceClock.c'), str(harness),
                    '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('IOSurface cleanup budget: sleep offsets, queue progress and saturation checked')
