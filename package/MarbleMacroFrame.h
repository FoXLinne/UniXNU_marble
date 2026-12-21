// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include <stdint.h>
// Optional software processing stage. Include the pinned QcomCamera headers
// only when building a consumer of completed GC02M1 RAW10 frames.
#include "QcomCamIsp.h"
namespace MarbleMacroFrame {
constexpr unsigned width=1600,height=1200,packedRow=2000;
constexpr unsigned previewWidth=800,previewHeight=600;
constexpr size_t nv12Bytes=previewWidth*previewHeight*3/2;
struct Frame {
    const uint8_t *base;
    size_t bytes;
    unsigned pitch;
    unsigned vc,dt;
    bool completed;
    uint32_t receiverErrors;
};
enum class Status { Ok, Pending, Receiver, BadFormat, BadBounds, Overlap, Conversion };
inline Status preview(const Frame &frame, QcomCamBayerFmt pattern, uint8_t *output, size_t capacity) {
    if (!frame.completed) return Status::Pending;
    if (frame.receiverErrors) return Status::Receiver;
    if (frame.vc || frame.dt!=0x2b || unsigned(pattern)>unsigned(QCOM_CAM_BAYER_GBRG))
        return Status::BadFormat;
    if (!frame.base || !output || frame.pitch<packedRow || frame.pitch>65535 ||
        size_t(frame.pitch)*height>frame.bytes || capacity<nv12Bytes) return Status::BadBounds;
    const uintptr_t src=reinterpret_cast<uintptr_t>(frame.base),dst=reinterpret_cast<uintptr_t>(output);
    if (src>UINTPTR_MAX-size_t(frame.pitch)*height || dst>UINTPTR_MAX-nv12Bytes)
        return Status::BadBounds;
    if (dst<src+size_t(frame.pitch)*height && src<dst+nv12Bytes) return Status::Overlap;
    return qcom_cam_debayer_raw10_to_nv12(frame.base,width,height,frame.pitch,pattern,
                                         output,previewWidth,previewHeight)==0 ?
        Status::Ok : Status::Conversion;
}
}
