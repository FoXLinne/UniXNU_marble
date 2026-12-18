// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal QRTR TFTP wire format. No VFS path is ever taken from a request.
// See linux-msm/tqftpserv (eb4b9a0), RFCs 1350, 2347, 2348, 2349 and 7440.
#pragma once
#include <stdint.h>
#include <stddef.h>

enum { MftMaxBlock=7680, MftMaxWindow=4, MftIndexBytes=69736, MftFileCount=415,
       MftPackBytes=47992244, MftRecordBytes=168, MftSessions=4 };
struct MftRequest {
    char name[128];
    uint32_t block, window, timeout, size, seek, present;
    bool write, probe;
};
static inline uint32_t mft_le32(const uint8_t *p) {
    return p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static inline unsigned mft_be16(const uint8_t *p) { return 256u*p[0]+p[1]; }
static inline uint8_t mft_lower(uint8_t c) { return c>='A' && c<='Z' ? c+32:c; }
static inline bool mft_equal(const char *a, const char *b, unsigned bound=128) {
    for (unsigned i=0;i<bound;i++) {
        if (mft_lower(a[i])!=mft_lower(b[i])) return false;
        if (!a[i]) return true;
    }
    return false;
}
static inline bool mft_field(const uint8_t *p,unsigned n,unsigned &at,const char *&v) {
    const unsigned begin=at;
    while (at<n && p[at]) ++at;
    if (at==n || at==begin) return false;
    v=reinterpret_cast<const char *>(p+begin); ++at; return true;
}
static inline bool mft_decimal(const char *s,uint32_t &v) {
    v=0;
    for (unsigned i=0;s[i];++i) {
        unsigned d=(unsigned)(s[i]-'0');
        if (i>=10 || d>9 || v>(UINT32_MAX-d)/10) return false;
        v=v*10+d;
    }
    return true;
}
static inline const char *mft_key(unsigned i) {
    switch (i) {
        case 0:return "blksize";case 1:return "timeoutms";case 2:return "tsize";
        case 3:return "wsize";case 4:return "rsize";default:return "seek";
    }
}
static inline unsigned mft_parse(const uint8_t *p,unsigned n,MftRequest &r) {
    if (!p || n<4 || n>1024 || (mft_be16(p)!=1 && mft_be16(p)!=2)) return 4;
    r={}; r.block=512; r.window=1; r.timeout=1000; r.write=p[1]==2;
    unsigned at=2;
    const char *path,*mode;
    if (!mft_field(p,n,at,path) || !mft_field(p,n,at,mode) || !mft_equal(mode,"octet")) return 4;
    r.probe=mft_equal(path,"/readwrite/server_check.txt");
    if (!r.probe) {
        if (r.write) return 2;
        const char prefix[]="/readonly/firmware/image/";
        for (unsigned i=0;i<sizeof prefix-1;i++) if (path[i]!=prefix[i]) return 1;
        path+=sizeof prefix-1;
        unsigned i=0;
        for (;path[i];++i) {
            if (i>=sizeof r.name-1 || path[i]=='\\' || (path[i]=='.' && path[i+1]=='.')) return 2;
            r.name[i]=path[i];
        }
        if (!i) return 1;
    }
    while (at<n) {
        const char *key,*val;
        if (!mft_field(p,n,at,key) || !mft_field(p,n,at,val)) return 8;
        unsigned k=0;
        while (k<6 && !mft_equal(key,mft_key(k))) k++;
        if (k==6) continue;
        uint32_t a;
        if ((r.present&(1u<<k)) || !mft_decimal(val,a)) return 8;
        r.present|=1u<<k;
        switch (k) {
            case 0: if (a<8 || a>65464) return 8; r.block=a>MftMaxBlock?MftMaxBlock:a;break;
            case 1: if (!a || a>60000) return 8; r.timeout=a;break;
            case 2: if (r.write && a>512) return 3; if (r.write) r.size=a;break;
            case 3: if (!a || a>65535) return 8; r.window=r.write?1:(a>MftMaxWindow?MftMaxWindow:a);break;
            case 4: if (r.write || !a) return 8; r.size=a;break;
            case 5: if (r.write && a) return 2; r.seek=a;break;
        }
    }
    return 0;
}
static inline bool mft_catalog(const uint8_t *pack,size_t len) {
    return pack && len==MftPackBytes && !__builtin_memcmp(pack,"MPRFS001",8) &&
        mft_le32(pack+8)==MftFileCount && mft_le32(pack+12)==MftIndexBytes;
}
static inline const uint8_t *mft_file(const uint8_t *pack,const char *name,unsigned &size,unsigned &index) {
    if (!pack || !name) return nullptr;
    for (unsigned i=0;i<MftFileCount;++i) {
        const uint8_t *entry=pack+16u+i*MftRecordBytes;
        if (!mft_equal(name,reinterpret_cast<const char *>(entry))) continue;
        const unsigned off=mft_le32(entry+128), n=mft_le32(entry+132);
        if (off<MftIndexBytes || off>MftPackBytes || n>MftPackBytes-off) return nullptr;
        size=n; index=i; return pack+off;
    }
    return nullptr;
}
static inline unsigned mft_oack(const MftRequest &r,uint32_t total,uint8_t *out,unsigned room) {
    if (room<2 || !out || !r.present) return 0;
    unsigned at=0; out[at++]=0;out[at++]=6;
    const unsigned fields[]={r.block,r.timeout,total,r.window,r.size,r.seek};
    for (unsigned i=0;i<6;++i) if (r.present&(1u<<i)) {
        const char *key=mft_key(i);
        do { if (at>=room) return 0; out[at++]=(uint8_t)*key; } while (*key++);
        unsigned x=fields[i],len=0; uint8_t digits[10];
        do { digits[len++]='0'+x%10;x/=10; } while (x);
        if (room-at<=len) return 0;
        while (len) out[at++]=digits[--len];
        out[at++]=0;
    }
    return at;
}
static inline unsigned mft_span(const MftRequest &r,unsigned total,unsigned &span) {
    if (r.seek>total || !r.block || r.block>MftMaxBlock) return 8;
    span=total-r.seek;
    if ((r.present&16u) && r.size<span) span=r.size;
    return span/r.block>=65535u ? 8 : 0;
}
