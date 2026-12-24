// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "xigua/XiguaFastrpcWire.h"
namespace MarbleSensorRpc {
using namespace XiguaFastrpcWire;
// marble_live.dts sdsprpc-smd. Only use dedicated compute contexts 13/14.
// CB15 has shared-cb set and must never be selected by the capture tool.
constexpr uint32_t kIova=0xf7ff0000u;
constexpr unsigned kControlPage=16*Page, ListenerSize=kControlPage-Page;
constexpr unsigned ReverseInput=16384, ReverseOutput=32768;
struct Response { uint32_t token,status,size; uint8_t data[ReverseOutput]; };
static_assert(kIova>=0x80000000 && kIova+kControlPage<=0xf8000000);
enum Step : unsigned { Waiting, Preparing, Attach, Init, Next, Open, Register, Listening, Request, Capabilities };
// The stock kernel uses handle 2, method 0 on root PD before attaching.
constexpr unsigned CapabilityCount=255;
constexpr uint32_t CapabilityMarker=0xa55a3cc3;
constexpr unsigned Client=101;
inline bool prepare(Step step,unsigned session,unsigned seq,bool domain,uint32_t handle,
                    uint8_t *stage,Layout &layout,uint8_t (&msg)[40],unsigned trial=0, const Response *previous=nullptr) {
    if ((session!=1 && session!=2) || !seq) return false;
    const bool listener=step==Init || step==Next;
    const unsigned slot=listener?1:0;
    if (trial>1) return false;
    const uint64_t dma=(uint64_t(session)<<32)|(kIova+slot*Page);
    // The opaque remote_buf.pv uses the low 32 bits of the dedicated
    // session IOVA. The real DMA address retains its session tag.
    const uint64_t cookie=uint32_t(dma);
    const char uri[]="file:///libadsp_default_listener1_skel.so?adsp_default_listener1_skel_handle_invoke&_modver=1.0&_dom=sdsp";
    const char legacy[]="adsp_default_listener";
    uint8_t args[16]={};
    Argument a[4]={};
    uint32_t h=0,sc=0,n=0;
    switch(step) {
    case Capabilities:
        put32(args,CapabilityCount);
        a[0]={args,4}; a[1]={nullptr,4*CapabilityCount};
        n=2; h=2; sc=scalars(0,1,1); break;
    case Attach:
        put32(args,Client); a[0]={args,4}; n=1; h=1; sc=scalars(0,1,0); break;
    case Init:
        h=domain?7:3; sc=scalars(domain?5:3,0,0); break;
    case Next:
        if (previous) {
            if (previous->size>ReverseOutput || (previous->status && previous->size)) return false;
            put32(args,previous->token);put32(args+4,previous->status);put32(args+8,previous->size);
            a[1]={previous->size?previous->data:nullptr,previous->size};
        }
        put32(args+12,previous?ReverseInput:2048);
        a[0]={args,16}; a[2]={nullptr,16}; a[3]={nullptr,previous?ReverseInput:2048u};
        n=4; h=domain?7:3; sc=scalars(domain?6:4,2,2); break;
    case Open: {
        const unsigned bytes=domain?sizeof(uri):sizeof(legacy);
        put32(args,bytes); put32(args+4,128);
        a[0]={args,8}; a[1]={reinterpret_cast<const uint8_t *>(domain?uri:legacy),bytes};
        a[2]={nullptr,8}; a[3]={nullptr,128};
        n=4; h=domain?8:0; sc=scalars(domain?2:0,2,2); break;
    }
    case Register:
        if (!handle || handle==UINT32_MAX) return false;
        h=handle; sc=scalars(domain?2:0,0,0); break;
    default: return false;
    }
    const bool query=step==Capabilities;
    const unsigned capacity=step==Next && previous?ListenerSize:Page;
    if (!pack(stage,capacity,cookie,dma,(step==Attach || query)?0:Client,listener?102:101,
              context(seq,slot,query?0:2),h,sc,a,n,layout,msg)) return false;
    if (query) {
        for (unsigned i=0;i<CapabilityCount;i++) put32(stage+layout.offset[1]+4*i,CapabilityMarker);
    } else if (step==Attach && trial) {
        // Keep the exact same argument and page, but use the 2 KiB boundary.
        // Only the byte offset in the page and the matching pv field change.
        put32(stage+layout.offset[0],0);
        layout.offset[0]=2048;
        put32(stage+layout.offset[0],Client);
        put64(stage,layout.cpu_virtual+layout.offset[0]);
        layout.used_bytes=layout.offset[0]+4;
    }
    return metadata_intact(stage,capacity,layout);
}
}
