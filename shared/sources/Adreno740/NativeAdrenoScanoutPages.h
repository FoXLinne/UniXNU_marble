// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

// Adapted from upstream NativeAdrenoScanoutSync::PageIndex. Each of marble's
// four slots maps at most 8192 pages. The display work loop rebuilds only
// inactive slots. GPU submissions may still be finishing a previous lookup.
struct NativeAdrenoScanoutPages {
    static constexpr unsigned capacity=16384;
    uint64_t first,version;
    uint32_t pages[capacity];
    static unsigned hash(uint32_t page) {return (page*2654435761u)>>18;}
    void publish(const uint64_t *pa,unsigned count) {
        __atomic_fetch_add(&version,1ull,__ATOMIC_ACQ_REL);
        for(auto &p:pages)__atomic_store_n(&p,0u,__ATOMIC_RELAXED);
        for(unsigned i=0;i<count;++i) {
            const uint32_t p=uint32_t(pa[i]>>12);
            unsigned j=hash(p);
            while(__atomic_load_n(pages+j,__ATOMIC_RELAXED))j=(j+1u)&(capacity-1u);
            __atomic_store_n(pages+j,p,__ATOMIC_RELAXED);
        }
        __atomic_store_n(&first,pa[0],__ATOMIC_RELAXED);
        __atomic_fetch_add(&version,1ull,__ATOMIC_RELEASE);
    }
    template<class Span>
    bool overlaps(uint64_t key,const Span *spans,size_t count,uint64_t offset,uint64_t bytes,uint64_t &clearVersion) const {
        const uint64_t v=__atomic_load_n(&version,__ATOMIC_ACQUIRE);
        if(!key || (v&1) || !v || key!=__atomic_load_n(&first,__ATOMIC_RELAXED))return false;
        if(clearVersion==v)return false;
        const uint64_t end=offset+bytes;
        bool alias=false;
        for(size_t i=0;i<count;++i) {
            const auto &s=spans[i];
            for(uint64_t n=0;n<s.bytes;n+=4096) {
                const uint32_t p=uint32_t((s.physical+n)>>12);
                unsigned j=hash(p);
                for(unsigned probe=0;probe<capacity;++probe) {
                    const uint32_t q=__atomic_load_n(pages+j,__ATOMIC_RELAXED);
                    if(!q)break;
                    if(q==p) {
                        alias=true;
                        if(s.offset+n<end && s.offset+n+4096>offset)return true;
                        break;
                    }
                    j=(j+1u)&(capacity-1u);
                }
            }
        }
        // Cache disjointness only for the entire pinned import, never a subrange.
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if(!alias && v==__atomic_load_n(&version,__ATOMIC_ACQUIRE))clearVersion=v;
        return false;
    }
};
