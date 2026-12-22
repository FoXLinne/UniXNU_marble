#include "../MarbleUbwcPolicy.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace MarbleUbwc;
    // Synthetic layout for coverage tests. No measured decoder or bank value.
    constexpr uint32_t format=0x34325258, offset=19*4096, body=4352*2400;
    Surface s{1080,2400,4352,format,offset,body,15,128,offset+body};
    Proof p{0x40030001,0x40030001,format,15,true,true,0};
    assert(select(s,{}).layout==Layout::Linear);
    assert(select(s,p).layout==Layout::Ubwc);
    auto reject=[](Surface a,Proof b,uint32_t why) {
        auto r=select(a,b);assert(r.layout==Layout::Linear && r.reason==why);
    };
    auto a=s;auto b=p;
    b.validatedDecoder++;reject(s,b,kNoHardwareProof);
    b=p;b.layoutVerified=false;reject(s,b,kNoHardwareProof);
    b=p;b.fenceComplete=false;reject(s,b,kFencePending);
    b=p;b.decoderErrors=1;reject(s,b,kDecoderError);
    a.format++;reject(a,p,kNoHardwareProof);
    a=s;a.width=0;reject(a,p,kBadDimensions);
    a=s;a.width=UINT32_MAX;reject(a,p,kBadStride);
    a=s;a.stride=4320;reject(a,p,kBadStride);
    a=s;a.highestBankBit=16;reject(a,p,kBadBankBit);
    a=s;a.flagPitch=64;reject(a,p,kBadMetadata);
    a=s;a.flagPitch=0;reject(a,p,kBadMetadata);
    a=s;a.metadataBytes-=4096;reject(a,p,kBadMetadata);
    a=s;a.height=UINT32_MAX;reject(a,p,kBadMetadata);
    a=s;a.bodyBytes--;reject(a,p,kBadBody);
    a=s;a.allocationBytes--;reject(a,p,kBadBody);
    a=s;a.bodyBytes=UINT32_MAX;reject(a,p,kBadBody);
    a=s;a.allocationBytes=UINT32_MAX;reject(a,p,kBadBody);
    puts("PASS 1080x2400 UBWC padded pitch, flag rows, bounds, proof, fence and error fallback");
}
