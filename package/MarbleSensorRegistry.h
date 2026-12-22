// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MARBLE_SENSOR_REGISTRY_H
#define MARBLE_SENSOR_REGISTRY_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace MarbleSensorRegistry {
// A bounded view of the vendor archive. No path is passed to a host filesystem.
struct File { const uint8_t *data; uint32_t size; };
class Archive {
    const uint8_t *base = nullptr;
    static uint32_t read32(const uint8_t *p) {
        return uint32_t(p[0]) | uint32_t(p[1])<<8 | uint32_t(p[2])<<16 | uint32_t(p[3])<<24;
    }
public:
    static constexpr unsigned Count = 32, Record = 96, Index = 16 + Count * Record;
    bool open(const uint8_t *p, size_t len) {
        base = nullptr;
        if (!p || len < Index || memcmp(p,"MSNSREG1",8) || read32(p+8)!=Count || read32(p+12)!=Index) return false;
        size_t cursor = Index;
        for (unsigned i=0;i<Count;++i) {
            const uint8_t *r = p+16+i*Record;
            size_t n=0;
            while (n<88 && r[n]) ++n;
            if (!n || n==88) return false;
            if (!i) {
                if (n!=14 || memcmp(r,"sns_reg_config",14)) return false;
            } else {
                if (n<=12 || memcmp(r,"config/",7) || memcmp(r+n-5,".json",5)) return false;
                for (size_t j=7;j<n;++j) {
                    unsigned c=r[j];
                    if (!((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') ||
                          c=='_' || c=='-' || c=='.')) return false;
                }
                if (i>1 && strcmp((const char *)r-Record,(const char *)r)>=0) return false;
            }
            const uint32_t size = read32(r+92);
            if (!size || size>65536 || read32(r+88)!=cursor || size>len-cursor) return false;
            cursor+=size;
        }
        if (cursor!=len) return false;
        base=p;
        return true;
    }
    const char *name(unsigned i) const {
        return base && i<Count ? reinterpret_cast<const char *>(base+16+i*Record) : nullptr;
    }
    bool lookup(const char *path, size_t bytes, File &file) const {
        file={nullptr,0};
        constexpr char prefix[]="/vendor/etc/sensors/";
        if (!base || !path || bytes<=sizeof(prefix)-1 || bytes>=sizeof(prefix)-1+88 ||
            memcmp(path,prefix,sizeof(prefix)-1)) return false;
        path+=sizeof(prefix)-1; bytes-=sizeof(prefix)-1;
        if (memchr(path,0,bytes)) return false;
        for (unsigned i=0;i<Count;++i) {
            const uint8_t *r=base+16+i*Record;
            if (!r[bytes] && !memcmp(path,r,bytes)) {
                file={base+read32(r+88),read32(r+92)};
                return true;
            }
        }
        return false;
    }
};
}
#endif
