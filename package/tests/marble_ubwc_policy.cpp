#include "../MarbleUbwcPolicy.h"
#include <cassert>
#include <cstdio>
int main() {
    using namespace MarbleUbwc;
    Surface s{1920, 1080, 7680, 0x34325258, 65536, 8u << 20, 15};
    assert(select(s, 0, true).layout == Layout::Linear);
    assert(select(s, 0x40030001u, false).reason == kNoHardwareProof);
    assert(select(s, 0x40030001u, true).layout == Layout::Ubwc);
    Surface bad = s; bad.width = 1919;
    assert(select(bad, 0x40030001u, true).reason == kBadDimensions);
    bad = s; bad.stride = 7679;
    assert(select(bad, 0x40030001u, true).reason == kBadStride);
    bad = s; bad.highestBankBit = 13;
    assert(select(bad, 0x40030001u, true).reason == kBadBankBit);
    bad = s; bad.metadataBytes = 0;
    assert(select(bad, 0x40030001u, true).reason == kBadMetadata);
    puts("PASS UBWC proof gate, surface geometry checks and linear fallback");
}
