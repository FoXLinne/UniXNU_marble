/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "MarbleIpaFirmware.h"

int marble_ipa_stage(QcomMdtImage *mdt, uint64_t size, QcomMdtRead read, void *context,
                     uint8_t *scratch, size_t capacity)
{
    if (!scratch || capacity < MARBLE_IPA_GSI_SIZE) return QcomMdtTooSmall;
    int rc = qcom_mdt_parse(mdt, size, read, context);
    if (rc) return rc;
    const QcomMdtSegment *hash = &mdt->segment[mdt->hash];
    if (mdt->elf64 || !mdt->relocatable || mdt->min_address != 0 ||
        !hash->file_size || hash->file_offset > size || hash->file_size > size - hash->file_offset)
        return QcomMdtBadHeaders;
    /* Validate all loads before modifying scratch. p_vaddr describes IPA
     * internal memory, while p_paddr is the offset in the PAS staging area. */
    for (unsigned i = 0; i < mdt->count; ++i) {
        const QcomMdtSegment *s = &mdt->segment[i];
        if (!s->load) continue;
        uint64_t at;
        if (!(s->flags & QCOM_MDT_RELOCATABLE) || s->file_offset > size ||
            s->file_size > size - s->file_offset ||
            qcom_mdt_place(mdt, i, MARBLE_IPA_GSI_BASE, MARBLE_IPA_GSI_SIZE, &at))
            return QcomMdtOutside;
        for (unsigned j = 0; j < i; ++j) {
            const QcomMdtSegment *prev = &mdt->segment[j];
            if (prev->load && at < prev->address + prev->memory_size &&
                prev->address < at + s->memory_size) return QcomMdtBadHeaders;
        }
    }
    __builtin_memset(scratch, 0, MARBLE_IPA_GSI_SIZE);
    for (unsigned i = 0; i < mdt->count; ++i) {
        const QcomMdtSegment *s = &mdt->segment[i];
        if (s->load && s->file_size && read(context, s->file_offset, scratch + s->address, (size_t)s->file_size)) {
            __builtin_memset(scratch, 0, MARBLE_IPA_GSI_SIZE);
            return QcomMdtReadError;
        }
    }
    return QcomMdtOk;
}
