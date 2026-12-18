/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MARBLE_IPA_FIRMWARE_H
#define MARBLE_IPA_FIRMWARE_H
#include "QcomMdt.h"
#ifdef __cplusplus
extern "C" {
#endif
/* marble_live.dtb: ipa_hw.memory-regions points to ipa_gsi_mem, not ipa_fw_mem. */
#define MARBLE_IPA_GSI_BASE 0x8b910000ull
#define MARBLE_IPA_GSI_SIZE 0xa000u
#define MARBLE_IPA_PAS_ID 15u

/* Supply ordinary scratch RAM, never MMIO. Only a successful result may be
 * submitted to PAS. The caller retains the MDT for qcom_mdt_metadata(). */
int marble_ipa_stage(QcomMdtImage *mdt, uint64_t size, QcomMdtRead read, void *context,
                     uint8_t *scratch, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
