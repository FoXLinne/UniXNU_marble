/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_BOOT_STATE_H
#define XIGUA_BASEBAND_BOOT_STATE_H
#include <stdint.h>
/* A running firmware/control plane is independent of its RF operating mode.
 * Resetting/shutting-down/unknown modes do not authorize an alive report. */
static inline unsigned xigua_baseband_firmware_bootstage(unsigned owner_ready,
    uint64_t owner_epoch, uint64_t observed_epoch, uint32_t now,
    uint32_t fresh_until, unsigned known, unsigned mode)
{
    if (owner_ready != 1 || !owner_epoch || owner_epoch != observed_epoch ||
        known != 1 || now >= fresh_until) return 0;
    return mode <= 3 || mode == 6 || mode == 7 ? 3 : 0;
}
#endif
