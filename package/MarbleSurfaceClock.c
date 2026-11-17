// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdint.h>

extern void clock_interval_to_absolutetime_interval(uint32_t, uint32_t, uint64_t *);
extern uint64_t mach_continuous_time(void);

__attribute__((used, noinline))
void native_marble_iosurface_cleanup_deadline(uint32_t interval, uint32_t scale,
                                            uint64_t *result)
{
    uint64_t ticks;
    clock_interval_to_absolutetime_interval(interval, scale, &ticks);
    if (__builtin_add_overflow(mach_continuous_time(), ticks, result))
        *result = UINT64_MAX;
}
