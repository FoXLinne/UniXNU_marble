// SPDX-License-Identifier: MIT
#include "../NativeAdrenoScanoutPages.h"
#include <cassert>
#include <cstdio>

struct Span {uint64_t offset,physical,bytes;};
int main() {
    NativeAdrenoScanoutPages slot{};
    uint64_t version=0;
    uint64_t pages[8192]{};
    for(unsigned i=0;i<8192;++i)pages[i]=0x100000000ull+8192ull*i;
    const Span import[]={{0,0x3000,4096},{4096,pages[8191]-4096,8192}};
    slot.publish(pages,8192);
    assert(!slot.overlaps(pages[0],import,2,0,8192,version));
    assert(!version);
    assert(slot.overlaps(pages[0],import,2,8191,2,version));
    assert(slot.overlaps(pages[0],import,2,8192,4096,version));
    assert(!slot.overlaps(pages[1],import,2,8192,4096,version));
    slot.publish(pages,8191);
    assert(!slot.overlaps(pages[0],import,2,0,12288,version));
    assert(version && version==slot.version);
    slot.publish(pages,8192);
    assert(slot.overlaps(pages[0],import,2,8192,1,version));
    puts("PASS 32 MiB scanout index, partial write overlap, disjoint cache, slot remap");
}
