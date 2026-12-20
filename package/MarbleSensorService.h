// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "MarbleSensorRpc.h"
#include "MarbleSensorFiles.h"
namespace MarbleSensorListener {
// All paths resolve against the compiled archive , board constants or CPU-only scratch RAM.
// Never pass an RPC path or handle to the OS.
struct Service {
    MarbleSensorRegistry::Archive archive;
    Files files;
    Ram ram;
    MarbleSensorRpc::Response response;
    uint32_t calls,diagnostic,bytesRead,pathTag;
    unsigned jsonOpens,dirEntries,lastError,errors;
    struct Dir {unsigned ticket,position;int depth;} dirs[4];
    bool opened;
    static bool stringArg(const Request::In &v) {
        return v.size && !v.data[v.size-1] && !memchr(v.data,0,v.size-1);
    }
    static bool configDir(const char *p) {
        return !strcmp(p,"/vendor/etc/sensors/config") || !strcmp(p,"/vendor/etc/sensors/config/");
    }
    static bool resolve(const Request::In &in,char (&local)[128],bool search) {
        if (!stringArg(in)) return false;
        const char *p=reinterpret_cast<const char *>(in.data);
        const char *prefix="";
        if (search && p[0]!='/') prefix=!strcmp(p,"sns_reg_config")?"/vendor/etc/sensors/":"/vendor/etc/sensors/config/";
        unsigned n=unsigned(strlen(prefix));
        if (in.size>sizeof(local)-n) return false;
        memcpy(local,prefix,n);memcpy(local+n,p,in.size);return true;
    }
    int fileOp(const Request &r) {
        int rc=files.invoke(r,archive,&ram);
        if (!rc && r.method==0 && r.in[1].size>=6 &&
            !memcmp(r.in[1].data+r.in[1].size-6,".json",6) &&
            !strncmp(reinterpret_cast<const char *>(r.in[1].data),"/vendor/etc/sensors/config/",27)) ++jsonOpens;
        return rc;
    }
    int fileRequest(Request &r) {
        if (!r.inputs || r.in[0].size<4) return 14;
        const auto *p=r.in[0].data;
        const uint32_t a=get32(p);
        char path[128]={};
        if (r.method==19) {
            if (r.inputs!=5 || r.outputs!=1 || r.in[0].size!=16 ||
                !resolve(r.in[3],path,true)) return 14;
            for(unsigned i=0;i<4;i++) if(get32(p+4*i)!=r.in[i+1].size || !stringArg(r.in[i+1])) return 14;
            uint8_t lengths[8];
            put32(lengths,uint32_t(strlen(path)+1)); put32(lengths+4,r.in[4].size);
            Request open=r; open.method=0;open.inputs=3;open.in[0]={lengths,8};
            open.in[1]={reinterpret_cast<const uint8_t *>(path),get32(lengths)};open.in[2]=r.in[4];
            return fileOp(open);
        }
        if (r.method==29 || r.method==24) {
            if (r.inputs!=2 || r.outputs || r.in[0].size!=(r.method==29?8u:4u) ||
                a!=r.in[1].size || !resolve(r.in[1],path,false)) return 14;
            if (r.method==24) return ram.change(path,nullptr);
            char name[128];
            return Ram::parse(path,name)>=0 && !*name ? 0 : 13;
        }
        if (r.method==31 && a==33) {
            char target[128];
            if (r.inputs!=3 || r.outputs || r.in[0].size!=12 || get32(p+4)!=r.in[1].size ||
                get32(p+8)!=r.in[2].size || !resolve(r.in[1],path,false) || !resolve(r.in[2],target,false)) return 14;
            return ram.change(path,target);
        }
        if (r.method==22 || r.method==26 || (r.method==31 && a==31)) {
            bool stat=r.method==31;
            if (r.inputs!=2 || r.outputs!=1 || r.in[0].size!=(stat?8u:4u) ||
                get32(p+(stat?4:0))!=r.in[1].size || !resolve(r.in[1],path,stat)) return 14;
            char name[128];
            int depth=Ram::parse(path,name);
            const bool dir=configDir(path) || (depth>=0 && !*name);
            MarbleSensorRegistry::File file={};
            Ram::Node *node=depth>=0?ram.find(name):nullptr;
            const bool found=dir || node || Files::lookup(archive,path,unsigned(strlen(path)),file);
            if (node) file.size=node->size;
            if (found) Files::adapt(path,file);
            if (r.method==22) {
                if (!r.out[0].size) return 14;
                r.out[0].data[0]=found;return 0;
            }
            if (!found) return 2;
            if (stat) {
                if (r.out[0].size<96) return 14;
                uint8_t *o=r.out[0].data;
                put32(o,96); put32(o+16,1);put32(o+24,(dir?0040555:0100444)|(depth>=0?0200:0));put32(o+28,1);
                put32(o+40,file.size);return 0;
            }
            if (!dir || r.out[0].size<8) return 2;
            for (auto &d:dirs) if (!d.ticket) {
                d={calls,depth<0?1u:0u,depth};
                XiguaFastrpcWire::put64(r.out[0].data,d.ticket);return 0;
            }
            return 24;
        }
        if (r.method==27 || r.method==28) {
            if (r.inputs!=1 || r.in[0].size!=8) return 14;
            Dir *d=nullptr;
            for (auto &v:dirs) if (v.ticket && v.ticket==XiguaFastrpcWire::get64(p)) d=&v;
            if (!d) return 9;
            if (r.method==27) {if(r.outputs) return 14;d->ticket=0;return 0;}
            if (r.outputs!=1 || r.out[0].size<264) return 14;
            auto *dst=r.out[0].data;
            const char *name=nullptr;
            if (d->depth<0) {
                name=archive.name(d->position);
                if (name) {name+=7;++dirEntries;++d->position;}
            } else {
                while (d->position<Ram::Count) {
                    const auto &v=ram.nodes[d->position++];
                    if (*v.name=='0'+d->depth) {name=v.name+1;break;}
                }
            }
            if (!name) {put32(dst+260,1);return 0;}
            put32(dst,d->position);memcpy(dst+4,name,strlen(name)+1);return 0;
        }
        if (r.method==16) {
            if (r.inputs!=2 || r.outputs!=2 || r.in[0].size!=8 || r.out[0].size<4 ||
                !stringArg(r.in[1]) || a!=r.in[1].size || get32(p+4)>r.out[1].size) return 14;
            const char *name=reinterpret_cast<const char *>(r.in[1].data);
            if (strcmp(name,"ADSP_LIBRARY_PATH") && strcmp(name,"DSP_LIBRARY_PATH")) return 2;
            constexpr char dirs[]="/vendor/etc/sensors;/vendor/etc/sensors/config";
            unsigned n=get32(p+4);
            put32(r.out[0].data,sizeof dirs);
            if(n) {if(n>sizeof dirs)n=sizeof dirs;memcpy(r.out[1].data,dirs,n-1);r.out[1].data[n-1]=0;}
            return 0;
        }
        const int rc=fileOp(r);
        if (!rc && r.method==4) bytesRead+=get32(r.out[0].data);
        if (!rc && r.method==20) bytesRead+=unsigned(strlen(reinterpret_cast<const char *>(r.out[1].data)));
        return rc;
    }
    bool dispatch(const uint8_t *header,const uint8_t *input,unsigned capacity) {
        if (calls>=4095) return false;
        ++calls;
        const unsigned h=get32(header+4),sc=get32(header+8),n=get32(header+12);
        response.token=get32(header);response.size=0;
        Request r={};
        int rc=14;
        unsigned kind=h==0?0:h==16?1:2,method=sc>>24;
        if(n<=capacity && r.decode(sc,input,n,response.data,sizeof response.data)) {
            if (h==0) {
                rc=r.remoteControl();
                if (!rc && !r.method && get32(r.out[0].data)==16) opened=true;
            } else if(h==16 && opened) rc=fileRequest(r);
            else rc=62;
            if (r.method==31 && r.inputs && r.in[0].size>=4) method=get32(r.in[0].data);
            unsigned index=h==16 && r.method==19?3:1;
            if (r.method!=5 && index<r.inputs && stringArg(r.in[index])) {
                uint32_t v=2166136261u;
                for(unsigned j=0;j+1<r.in[index].size;j++) v=(v^r.in[index].data[j])*16777619u;
                pathTag=v&65535;
            }
            if (!rc) response.size=r.used;
        }
        if (rc) {++errors;lastError=(pathTag<<16)|((method&255)<<8)|(rc&255);}
        response.status=uint32_t(rc);
        diagnostic=calls | (kind<<12) | ((method&63)<<14) | ((response.status&255)<<20) |
                   (uint32_t(opened)<<28) | (uint32_t(bytesRead!=0)<<29);
        return true;
    }
};
}
