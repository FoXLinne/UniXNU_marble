/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM7475 apps SMMU (0x15000000) dynamic context bank, ASID, and masked SMR allocator/router. */
#ifndef MARBLE_APPS_SMMU_H
#define MARBLE_APPS_SMMU_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MARBLE_APPS_SMMU_BASE 0x15000000ULL
#define MARBLE_APPS_SMMU_SIZE 0x00100000ULL
#define MARBLE_APPS_SMMU_MAX_STREAMS 4u

struct marble_apps_smmu_io {
    void *context;
    uint32_t (*read)(void *context, uint32_t offset);
    void (*write)(void *context, uint32_t offset, uint32_t value);
};

struct marble_apps_smmu_domain {
    unsigned bank, asid, pages, count;
    unsigned slots[MARBLE_APPS_SMMU_MAX_STREAMS];
    uint16_t sids[MARBLE_APPS_SMMU_MAX_STREAMS];
    uint16_t masks[MARBLE_APPS_SMMU_MAX_STREAMS];
    bool routed;
    uint32_t id0, id1, id2;
    unsigned free_slots, unused_banks, exhausted;
};

// Reacquisition after a verified disable and ASID sync. Reject a changed
// table root, a new owner, a faulting bank or overlapping stream routes.
int marble_apps_smmu_pick_owned(const struct marble_apps_smmu_io *,unsigned owned,uint64_t prior_ttbr,
                               const uint16_t *, const uint16_t *,unsigned,struct marble_apps_smmu_domain *);
int marble_apps_smmu_pick(const struct marble_apps_smmu_io *, const uint16_t *sids, const uint16_t *masks, unsigned count,
                          struct marble_apps_smmu_domain *);
int marble_apps_smmu_route(const struct marble_apps_smmu_io *, struct marble_apps_smmu_domain *);
void marble_apps_smmu_unroute(const struct marble_apps_smmu_io *, struct marble_apps_smmu_domain *);
#ifdef __cplusplus
}
#endif
#endif
