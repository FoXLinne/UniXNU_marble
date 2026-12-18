#pragma once
#include "coachz_ipa_qmi.h"

// Marble DT hw-ver 22, IPA_5_1 (non-APQ), GSI 3.0.
// LineageOS android_kernel_xiaomi_sm8450-modules lineage-24.0 dataipa:
// ipa_utils.c ipa_5_1_mem_part, ipa_qmi_service.c and ipa_qmi_service_v01.c.
// Encoding only. Caller must establish SMMU, SRAM tables and GSI before TX.
enum { MarbleWanTx = 2, MarbleWanRx = 23, MarbleCommandTx = 14, MarbleLanRx = 16 };
static inline size_t marble_ipa_init_request(uint8_t *out, size_t room, uint16_t txn,
                                             uint32_t flavor, uint32_t shared,
                                             uint32_t platform, uint32_t q6_bytes, uint32_t q6_pa)
{
    // Only the measured, unrestricted 0x5000-byte SRAM profile is supported.
    if (!out || !txn || flavor != 0x10141024 || shared != 0xa00 ||
        platform != CI_PLATFORM_MSM_ANDROID || q6_bytes != 0x9000 ||
        (q6_pa & 7) || q6_pa < 0x80900000 || q6_pa > 0x80b00000 - q6_bytes) return 0;
    struct ci_buf b = {out, room, 0, 0};
    ci_header(&b, CI_QMI_REQUEST, txn, CI_INIT_DRIVER);
    ci_tlv_u32(&b, 0x10, platform);
    ci_tlv_pair(&b, 0x11, 0x1708, 0x1947);
    ci_tlv_pair(&b, 0x12, 0x1528, 10);
    ci_tlv_pair(&b, 0x13, 0x1668, 10);
    ci_tlv_u32(&b, 0x14, 0x1308);
    ci_tlv_u32(&b, 0x15, 0x1408);
    ci_tlv_pair(&b, 0x16, 0x3898, 0xd48);
    ci_tlv_u32(&b, 0x17, MarbleWanRx);
    // Initial boot omits SSR and the absent compression table.
    ci_tlv_pair(&b, 0x19, 0x1b40, 0x265f);
    ci_tlv_pair(&b, 0x1b, 0x1488, 10);
    ci_tlv_pair(&b, 0x1c, 0x15c8, 10);
    ci_tlv_u32(&b, 0x1d, 0x1288);
    ci_tlv_u32(&b, 0x1e, 0x1388);
    ci_tlv_u32(&b, 0x1f, 0x2868);
    ci_tlv_u32(&b, 0x20, 0x60);
    ci_tlv_u32(&b, 0x21, 0x4fe8);
    ci_tlv_u32(&b, 0x22, 0x18);
    ci_u8(&b, 0x23); ci_u16(&b, 10);
    ci_u32(&b, 0x2cd0); ci_u32(&b, 52 * 16);
    ci_u8(&b, 128); ci_u8(&b, 179);
    ci_tlv_pair(&b, 0x24, 0, q6_bytes);
    // Non-APQ peripheral statistics occupy the first 2 KiB of SMEM item 497.
    ci_tlv_pair(&b, 0x25, q6_pa, 2048);
    return ci_finish(&b);
}
