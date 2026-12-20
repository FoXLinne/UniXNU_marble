// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "MarbleSensorListener.h"
#include "MarbleSensorRegistry.h"

namespace MarbleSensorListener {
// CPU-only scratch space, destroyed with this boot. No OS paths, descriptors
// or physical addresses. The only writable names are under /ram/sensors.
struct Ram {
    enum {Count=256, Capacity=384*1024};
    struct Node { char name[128]; unsigned start,size,reserved; bool busy; };
    Node nodes[Count];
    uint8_t data[Capacity];
    unsigned used,created,written;
    static bool prefix(const char *p) {
        return !strncmp(p,"/ram/sensors",12) && (p[12]=='/' || !p[12]);
    }
    // Only two directory levels are valid. Resolve the DSP's relative
    // metadata paths locally, rejecting any escape past the root.
    static int parse(const char *p,char (&name)[128]) {
        if (!prefix(p)) return -1;
        unsigned depth=0;
        p+=12;
        for (;;) {
            while (*p=='/') ++p;
            if (!*p) {name[0]=0;return int(depth);}
            const char *q=p;
            while (*q && *q!='/') ++q;
            unsigned n=unsigned(q-p);
            if (n==2 && !memcmp(p,"..",2)) {
                if (!depth) return -1;
                --depth;
            } else if (n==1 && *p=='.') {
                // same directory
            } else if (depth<2 && n==8 && !memcmp(p,"registry",8)) ++depth;
            else {
                if (*q || !n || n+2>sizeof name) return -1;
                for (unsigned j=0;j<n;++j) {
                    unsigned c=p[j];
                    if (!((c>='0' && c<='9') || (c>='a' && c<='z') || (c>='A' && c<='Z') ||
                          c=='.' || c=='_' || c=='-')) return -1;
                }
                name[0]=char('0'+depth);memcpy(name+1,p,n);name[n+1]=0;
                return int(depth);
            }
            p=q;
        }
    }
    Node *find(const char *name) {
        if (*name) for (auto &n:nodes) if (!strcmp(n.name,name)) return &n;
        return nullptr;
    }
    int change(const char *from,const char *to) {
        char a[128],b[128];
        if (parse(from,a)<0 || !*a || (to && (parse(to,b)<0 || !*b))) return 13;
        Node *src=find(a),*dst=to?find(b):nullptr;
        if (!src) return 2;
        if (src->busy || (dst && dst->busy)) return 16;
        if (src==dst) return 0;
        if (dst) dst->name[0]=0;
        if (to) memcpy(src->name,b,strlen(b)+1);
        else src->name[0]=0;
        return 0;
    }
    int open(const char *path,const char *mode,Node *&node,bool &write,bool &read,unsigned &offset) {
        char name[128];
        if (parse(path,name)<0 || !*name) return 13;
        if (mode[0]!='r' && mode[0]!='w' && mode[0]!='a') return 13;
        bool plus=false,binary=false;
        for (const char *p=mode+1;*p;++p) {
            if (*p=='+' && !plus) plus=true;
            else if (*p=='b' && !binary) binary=true;
            else return 13;
        }
        node=find(name);
        if (!node && *mode=='r') return 2;
        if (!node) {
            for (auto &v:nodes) if (!*v.name) {node=&v;break;}
            if (!node) return 28;
            memcpy(node->name,name,strlen(name)+1);node->size=0;++created;
        }
        if (node->busy) return 16;
        node->busy=true;
        write=plus || *mode!='r';read=plus || *mode=='r';
        if (*mode=='w') node->size=0;
        offset=*mode=='a'?node->size:0;
        return 0;
    }
    int store(Node &v,unsigned off,const uint8_t *src,unsigned n) {
        if (off>v.size || n>Capacity-off) return 28;
        const unsigned end=off+n;
        if (end>v.reserved) {
            unsigned cap=(end+63)&~63u;
            if (v.start+v.reserved==used) {
                if (cap>Capacity-v.start) return 28;
            } else {
                if (cap>Capacity-used) return 28;
                if (v.size) memcpy(data+used,data+v.start,v.size);
                v.start=used;
            }
            v.reserved=cap;used=v.start+cap;
        }
        if (n) memcpy(data+v.start+off,src,n);
        if (end>v.size) v.size=end;
        written+=n;return 0;
    }
};
}
