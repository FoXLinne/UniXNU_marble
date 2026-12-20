// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../MarbleMacroFrame.h"
#include <cassert>
#include <cstdio>
#include <vector>
#include <algorithm>
int main() {
    using namespace MarbleMacroFrame;
    constexpr unsigned pitch=2048;
    std::vector<uint8_t> raw(pitch*height,0xa5), nv(nv12Bytes+1,0x5a);
    for(unsigned y=0;y<height;++y)
        for(unsigned x=0;x<width;x+=4) {
            const uint16_t level=x<width/2?100:800;
            qcom_cam_raw10_pack4(&raw[y*pitch+5*(x/4)],level,level,level,level);
        }
    Frame frame{raw.data(),raw.size(),pitch,0,0x2b,true,0};
    auto render=[&](Frame f) {return preview(f,QCOM_CAM_BAYER_RGGB,nv.data(),nv12Bytes);};
    auto bad=frame;bad.completed=false;assert(render(bad)==Status::Pending);
    bad=frame;bad.receiverErrors=1;assert(render(bad)==Status::Receiver);
    bad=frame;bad.bytes--;assert(render(bad)==Status::BadBounds);
    bad=frame;bad.pitch=1999;assert(render(bad)==Status::BadBounds);
    bad=frame;bad.pitch=UINT32_MAX;assert(render(bad)==Status::BadBounds);
    bad=frame;bad.vc=1;assert(render(bad)==Status::BadFormat);
    bad=frame;bad.dt=0x2a;assert(render(bad)==Status::BadFormat);
    assert(preview(frame,QCOM_CAM_BAYER_BGGR,nv.data(),nv12Bytes-1)==Status::BadBounds);
    assert(preview(frame,QCOM_CAM_BAYER_BGGR,raw.data()+7,nv12Bytes)==Status::Overlap);
    assert(std::all_of(nv.begin(),nv.end(),[](uint8_t x){return x==0x5a;}));
    for(auto fmt:{QCOM_CAM_BAYER_BGGR,QCOM_CAM_BAYER_RGGB,QCOM_CAM_BAYER_GRBG,QCOM_CAM_BAYER_GBRG}) {
        assert(preview(frame,fmt,nv.data(),nv12Bytes)==Status::Ok);
        assert(nv[0]<nv[previewWidth-1] && nv.back()==0x5a);
        for(size_t i=previewWidth*previewHeight;i<nv12Bytes;++i)assert(nv[i]>=126 && nv[i]<=130);
    }
    auto first=nv;
    for(unsigned y=0;y<height;++y)
        std::fill_n(&raw[y*pitch+packedRow],pitch-packedRow,0);
    assert(render(frame)==Status::Ok && nv==first);
    puts("PASS synthetic GC02M1 1600x1200 packed RAW10 to 800x600 NV12, padding, bounds, completion and receiver errors");
}
