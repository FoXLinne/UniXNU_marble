// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MARBLE_DSP_IMAGE_H
#define MARBLE_DSP_IMAGE_H
#include "QcomMdt.h"
#include <string.h>
// Bind a signed image to its bytes for the entire PAS transaction.
struct MarbleDspImage {
    QcomMdtImage mdt;
    const uint8_t *data;
    uint64_t size;
    static int read(void *ctx, uint64_t offset, void *out, size_t length) {
        auto *image = static_cast<MarbleDspImage *>(ctx);
        if (!image || !image->data || !out || offset > image->size || length > image->size - offset)
            return QcomMdtReadError;
        memcpy(out, image->data + offset, length);
        return QcomMdtOk;
    }
    int open(const uint8_t *bytes, uint64_t length) {
        data = bytes;
        size = length;
        return qcom_mdt_parse(&mdt, size, read, this);
    }
    int metadata(uint8_t *out, uint64_t bytes) {
        return qcom_mdt_metadata(&mdt, read, this, out, bytes);
    }
    int segment(const QcomMdtSegment &s, uint64_t done, void *out, size_t length) {
        if (done > s.file_size || length > s.file_size - done ||
            s.file_offset > size || done > size - s.file_offset) return QcomMdtReadError;
        return read(this, s.file_offset + done, out, length);
    }
};
#endif
