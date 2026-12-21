// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "MarbleSensorListener.h"
#include "MarbleSensorRegistry.h"
#include "MarbleSensorRam.h"

namespace MarbleSensorListener {
// Read-only archive and optional volatile registry output. Handles are opaque monotonically
// issued tickets, never OS file descriptors. No fallback to an OS filesystem.
class Files {
    struct Entry { MarbleSensorRegistry::File file; uint32_t offset,ticket; Ram::Node *node; bool write,read,append; };
    Entry entries[8]={};
    uint32_t serial=0;
    static bool str(const Request::In &s,unsigned n) {
        return n && n==s.size && !s.data[n-1] && !memchr(s.data,0,n-1);
    }
public:
    // Derived from the vendor config. Only include board attributes with
    // known values and route every output to the volatile namespace.
    static constexpr char runtime[]=
        "version=12\n"
        "file=hw_platform=/sys/devices/soc0/hw_platform\n"
        "file=platform_subtype_id=/sys/devices/soc0/platform_subtype_id\n"
        "file=soc_id=/sys/devices/soc0/soc_id\n"
        "file=output=/ram/sensors/registry/registry\n";
    static void adapt(const char *path,MarbleSensorRegistry::File &f) {
        if (!strcmp(path,"/vendor/etc/sensors/sns_reg_config"))
            f={reinterpret_cast<const uint8_t *>(runtime),sizeof(runtime)-1};
    }
    static bool lookup(const MarbleSensorRegistry::Archive &archive,const char *name,unsigned n,
                       MarbleSensorRegistry::File &file) {
        if (archive.lookup(name,n,file)) return true;
        // The device tree identifies ukee-mtp, SoC 0x24f and subtype 0.
        // These are immutable text entries, never host or Android paths.
        const char *v=nullptr;
        if (!strcmp(name,"/sys/devices/soc0/soc_id")) v="591\n";
        else if (!strcmp(name,"/sys/devices/soc0/hw_platform")) v="MTP\n";
        else if (!strcmp(name,"/sys/devices/soc0/platform_subtype_id")) v="0\n";
        if (!v) return false;
        file={reinterpret_cast<const uint8_t *>(v),uint32_t(strlen(v))};
        return true;
    }
    int invoke(const Request &r,const MarbleSensorRegistry::Archive &archive,Ram *ram=nullptr) {
        if (!r.inputs || r.in[0].size<4) return 14;
        const uint8_t *p=r.in[0].data;
        const auto first=get32(p);
        if (r.method==0) {
            if (r.inputs!=3 || r.outputs!=1 || r.in[0].size!=8 || r.out[0].size<4 ||
                !str(r.in[1],first) || !str(r.in[2],get32(p+4))) return 14;
            const char *path=reinterpret_cast<const char *>(r.in[1].data);
            const char *mode=reinterpret_cast<const char *>(r.in[2].data);
            if(serial==0x7fffffff) return 24;
            for(auto &entry:entries) if(!entry.ticket) {
                Entry v={};
                if (ram && Ram::prefix(path)) {
                    int rc=ram->open(path,mode,v.node,v.write,v.read,v.offset);
                    if (rc) return rc;
                    v.append=*mode=='a';
                } else {
                    if (strcmp(mode,"r") && strcmp(mode,"rb")) return 13;
                    if (!lookup(archive,path,first-1,v.file)) return 2;
                    if (ram) adapt(path,v.file);
                    v.read=true;
                }
                v.ticket=++serial;entry=v;
                put32(r.out[0].data,entry.ticket);return 0;
            }
            return 24;
        }
        if (r.inputs!=(r.method==5?2u:1u)) return 20;
        Entry *e=nullptr;
        for(auto &v:entries) if(first && v.ticket==first) {e=&v;break;}
        if (!e) return 9;
        if (e->node) {
            if (!ram) return 9;
            e->file={ram->data+e->node->start,e->node->size};
        }
        if ((r.method==4 || r.method==20) && !e->read) return 9;
        switch(r.method) {
        case 2: case 23:
            return r.outputs || r.in[0].size!=4 ? 14 : 0;
        case 5: {
            if (r.in[0].size!=8 || r.outputs!=1 || r.out[0].size<8 || get32(p+4)>r.in[1].size) return 14;
            if (!e->write || !e->node || !ram) return 13;
            unsigned n=get32(p+4),off=e->append?e->node->size:e->offset;
            int rc=ram->store(*e->node,off,r.in[1].data,n);
            if (rc) return rc;
            e->offset=off+n;put32(r.out[0].data,n);put32(r.out[0].data+4,0);return 0;
        }
        case 3:
            if(r.outputs) return 14;
            if (e->node) e->node->busy=false;
            *e={};return 0;
        case 4: {
            if(r.in[0].size!=8 || r.outputs!=2 || r.out[0].size<8) return 14;
            const unsigned requested=get32(p+4),left=e->file.size-e->offset;
            if(requested>r.out[1].size) return 14;
            const unsigned n=requested<left?requested:left;
            if(n) memcpy(r.out[1].data,e->file.data+e->offset,n);
            e->offset+=n;put32(r.out[0].data,n);put32(r.out[0].data+4,n<requested);return 0;
        }
        case 20: {
            if(r.in[0].size!=8 || r.outputs!=2 || r.out[0].size<4) return 14;
            const unsigned cap=get32(p+4);
            if(cap<2 || cap>r.out[1].size) return 14;
            unsigned n=0;
            while (n<cap-1 && e->offset<e->file.size) {
                const uint8_t ch=e->file.data[e->offset++];
                r.out[1].data[n++]=ch;
                if(ch==10) break;
            }
            r.out[1].data[n]=0;
            put32(r.out[0].data,!n); return 0;
        }
        case 12: case 13:
            if(r.outputs!=1 || r.out[0].size<4) return 14;
            put32(r.out[0].data,r.method==12 && e->offset==e->file.size);return 0;
        case 8:
            if(r.outputs!=1 || r.out[0].size<4) return 14;
            put32(r.out[0].data,e->offset);return 0;
        case 9: {
            if(r.in[0].size!=12 || r.outputs) return 14;
            const unsigned whence=get32(p+8);
            int64_t off=int32_t(get32(p+4));
            if(whence==1) off+=e->offset;
            else if(whence==2) off+=e->file.size;
            else if(whence!=0) return 22;
            if(off<0 || off>e->file.size) return 22;
            e->offset=uint32_t(off);return 0;
        }
        case 10:
            if(r.outputs!=1 || r.out[0].size<8) return 14;
            XiguaFastrpcWire::put64(r.out[0].data,e->file.size);return 0;
        case 11:
            if(r.outputs) return 14;
            e->offset=0;return 0;
        default: return 20;
        }
    }
};
}
