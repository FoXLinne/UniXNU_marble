/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "MarbleAppsSmmu.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

#define S2CR_FAULT (2u << 16)
#define SMR_VALID (1u << 31)

static uint32_t rd(const struct marble_apps_smmu_io *io, uint32_t o) {return io->read(io->context, o);}
static void wr(const struct marble_apps_smmu_io *io, uint32_t o, uint32_t v) {io->write(io->context, o, v);}

static bool smr_overlaps(uint16_t id_a, uint16_t mask_a, uint16_t id_b, uint16_t mask_b)
{
    return !((id_a ^ id_b) & 0x7fffu & ~(uint32_t)(mask_a | mask_b));
}

int marble_apps_smmu_pick_owned(const struct marble_apps_smmu_io *io, unsigned owned, uint64_t prior_ttbr, const uint16_t *sids, const uint16_t *masks, unsigned count,
                          struct marble_apps_smmu_domain *d)
{
    if (!io || !io->read || !io->write || !sids || !d || !count || count > MARBLE_APPS_SMMU_MAX_STREAMS) return -EINVAL;
    for (unsigned i = 0; i < count; ++i) {
        const uint16_t mi = masks ? masks[i] : 0;
        if (sids[i] > 0x7fff || mi > 0x7fff) return -EINVAL;
        for (unsigned j = 0; j < i; ++j) {
            const uint16_t mj = masks ? masks[j] : 0;
            if (smr_overlaps(sids[i], mi, sids[j], mj)) return -EINVAL;
        }
    }
    *d = (struct marble_apps_smmu_domain){0};
    const uint32_t id0 = rd(io, 0x20), id1 = rd(io, 0x24), id2 = rd(io, 0x28);
    d->id0 = id0; d->id1 = id1; d->id2 = id2;
    const unsigned slots = id0 & 255, banks = id1 & 255, pages = 1u << (((id1 >> 28) & 7) + 1);
    if (!(id0 & (1u << 30)) || !(id0 & (1u << 27)) || (id0 & (1u << 8)) || !(id2 & (1u << 12)) || !slots || slots > 128 || banks < 2 ||
        banks > 128 || (id1 >> 31) || (pages + banks) * 4096u > MARBLE_APPS_SMMU_SIZE)
        return -ENOTSUP;
    const uint32_t scr0 = rd(io, 0);
    if ((scr0 & 1) || !(scr0 & (1u << 10))) return -ENOTSUP;
    bool used[128] = {false};
    unsigned found = 0;
    for (unsigned i = 0; i < slots; ++i) {
        const uint32_t smr = rd(io, 0x800 + i * 4), s2cr = rd(io, 0xc00 + i * 4);
        if (!(smr & SMR_VALID)) {
            d->free_slots++;
            if (found < count) d->slots[found++] = i;
            continue;
        }
        if (((s2cr >> 16) & 3) == 0 && (s2cr & 255) < banks) used[s2cr & 255] = true;
        const uint16_t sid = (uint16_t)(smr & 0x7fffu), mask = (uint16_t)((smr >> 16) & 0x7fffu);
        for (unsigned k = 0; k < count; ++k) {
            const uint16_t mk = masks ? masks[k] : 0;
            if (smr_overlaps(sid, mask, sids[k], mk)) return -EBUSY;
        }
    }
    if (found < count) {d->exhausted = 1; return -ENOSPC;}
    unsigned bank = banks;
    for (unsigned i = 1; i < banks; ++i) {
        if (used[i] || (owned && owned!=i)) continue;
        d->unused_banks++;
        const unsigned cb = (pages + i) * 4096;
        const uint32_t cbar=rd(io,0x1000+i*4),cba2r=rd(io,0x1800+i*4);
        // Reset SCTLR carries non-enable bits. Only the M bit denotes an
        // active bank. For reacquisition require our exact disabled state.
        if ((!owned && (cbar || cba2r)) || (rd(io,cb)&(owned?~0u:1u)) ||
            (rd(io,cb+0x58)&0xc00001feu)) continue;
        if (owned) {
            if (!prior_ttbr || cbar!=0x1f300 || cba2r!=1 ||
                rd(io,cb+0x20)!=(uint32_t)prior_ttbr || rd(io,cb+0x24)!=(uint32_t)(prior_ttbr>>32)) continue;
        }
        bank = i;
        break;
    }
    if (bank == banks) {d->exhausted = 2; return -ENOSPC;}
    unsigned asid = 0;
    for (unsigned candidate = 1; candidate < 256 && !asid; ++candidate) {
        bool taken = false;
        for (unsigned i = 0; i < banks && !taken; ++i) {
            const unsigned cb = (pages + i) * 4096;
            if (!used[i] && !(rd(io, cb) & 1)) continue;
            taken = (rd(io, cb + 0x24) >> 16) == candidate || (rd(io, cb + 0x2c) >> 16) == candidate;
        }
        if (!taken) asid = candidate;
    }
    if (!asid) {d->exhausted = 3; return -ENOSPC;}
    d->bank = bank; d->asid = asid; d->pages = pages; d->count = count;
    for (unsigned k = 0; k < count; ++k) {
        d->sids[k] = sids[k];
        d->masks[k] = masks ? masks[k] : 0;
    }
    return 0;
}

int marble_apps_smmu_pick(const struct marble_apps_smmu_io *io, const uint16_t *sids,
                          const uint16_t *masks,unsigned count,struct marble_apps_smmu_domain *d)
{
    return marble_apps_smmu_pick_owned(io,0,0,sids,masks,count,d);
}

int marble_apps_smmu_route(const struct marble_apps_smmu_io *io, struct marble_apps_smmu_domain *d)
{
    if (!io || !d || !d->count || d->routed) return -EINVAL;
    for (unsigned k = 0; k < d->count; ++k) {
        const unsigned slot = d->slots[k];
        const uint32_t smr = SMR_VALID | ((uint32_t)d->masks[k] << 16) | d->sids[k];
        wr(io, 0xc00 + slot * 4, d->bank);
        if (rd(io, 0xc00 + slot * 4) != d->bank) {d->count = k + 1; marble_apps_smmu_unroute(io, d); return -EIO;}
        wr(io, 0x800 + slot * 4, smr);
        if (rd(io, 0x800 + slot * 4) != smr) {d->count = k + 1; marble_apps_smmu_unroute(io, d); return -EIO;}
    }
    d->routed = true;
    return 0;
}

void marble_apps_smmu_unroute(const struct marble_apps_smmu_io *io, struct marble_apps_smmu_domain *d)
{
    if (!io || !d) return;
    for (unsigned k = 0; k < d->count; ++k) {
        wr(io, 0xc00 + d->slots[k] * 4, S2CR_FAULT);
        wr(io, 0x800 + d->slots[k] * 4, 0);
    }
    d->routed = false;
}
