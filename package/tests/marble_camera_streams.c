// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the board allocator with simulated registers only. Never route.
#include "../MarbleAppsSmmu.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
static uint32_t regs[MARBLE_APPS_SMMU_SIZE / 4];
static uint32_t read_reg(void *ctx, uint32_t offset) {
    assert(offset < MARBLE_APPS_SMMU_SIZE && !(offset & 3));
    return ((uint32_t *)ctx)[offset / 4];
}
static void no_write(void *ctx, uint32_t offset, uint32_t value) {
    (void)ctx; (void)offset; (void)value;
    assert(0 && "planning must not write");
}
int main(void) {
    const struct marble_apps_smmu_io io = {regs, read_reg, no_write};
    struct marble_apps_smmu_domain plan;
    const uint16_t sid[] = {0x800,0x820,0xc00,0xc20,0x840,0x860,0xc40,0xc60};
    const uint16_t masks[] = {0x460,0x460};
    regs[0] = 1u << 10;
    regs[0x20/4] = (1u << 30) | (1u << 27) | 16;
    regs[0x24/4] = (3u << 28) | 8;
    regs[0x28/4] = 1u << 12;
    assert(marble_apps_smmu_pick(&io,sid,masks,2,&plan) == -EINVAL);
    for(unsigned i=0;i<8;++i) {
        assert((sid[i] & ~masks[0]) == sid[0]);
        regs[0x800/4] = (1u << 31) | sid[i];
        assert(marble_apps_smmu_pick(&io,sid,masks,1,&plan) == -EBUSY);
    }
    regs[0x800/4] = (1u << 31) | 0x1801; // audio
    assert(!marble_apps_smmu_pick(&io,sid,masks,1,&plan));
    assert(plan.count == 1 && plan.slots[0] == 1 && !plan.routed);
    puts("PASS all eight IFE/SFE collisions rejected, separate audio preserved, no routing");
    return 0;
}
