/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_FASTRPC_WIRE_H
#define XIGUA_FASTRPC_WIRE_H
#include <stdint.h>
#include <stddef.h>

namespace XiguaFastrpcWire {
constexpr uint32_t Page=4096, Alignment=128, MaximumArguments=16, MaximumBuffer=1u<<20;
// OnePlus adsprpc:16 fd entries,64 CRC entries,12 DSP perf entries,early hint.
constexpr uint32_t MetadataTail=16*8+64*4+12*8+4;
struct Argument { const uint8_t *input; uint32_t bytes; };
struct Layout {
    uint32_t count,input_count,metadata_bytes,used_bytes,mapped_bytes;
    uint32_t offset[MaximumArguments],length[MaximumArguments];
    uint64_t cpu_virtual,dsp_dma,context;
};
static inline uint32_t get32(const uint8_t *p){
    return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);
}
static inline uint64_t get64(const uint8_t *p){return get32(p)|(uint64_t(get32(p+4))<<32);}
static inline void put32(uint8_t *p,uint32_t x){for(unsigned i=0;i<4;++i)p[i]=uint8_t(x>>(8*i));}
static inline void put64(uint8_t *p,uint64_t x){for(unsigned i=0;i<8;++i)p[i]=uint8_t(x>>(8*i));}
static inline uint64_t context(uint64_t generation,uint16_t slot,uint8_t pd){
    return generation&&generation<=0xffffffffffffULL&&slot<1024&&pd<=2
        ? (generation<<16)|(uint64_t(slot)<<6)|pd : 0;
}
static inline uint32_t scalars(uint8_t method,uint8_t input,uint8_t output){
    return method<32 ? (uint32_t(method)<<24)|(uint32_t(input)<<16)|(uint32_t(output)<<8) : 0xffffffffu;
}
static inline bool overlap(uint64_t first,uint64_t bytes,uint64_t second,uint64_t size){
    return bytes&&size&&first<second+size&&second<first+bytes;
}
// Writes ordinary CPU staging memory only. Copy to owned DMA with the driver's
// guarded access/barrier path; never pass a Device-memory mapping as staging.
// Output locations are saved here, never taken from DSP-returned pointers.
static inline bool pack(uint8_t *staging,uint32_t capacity,uint64_t cpu_virtual,uint64_t dsp_dma,
                        uint32_t pid,uint32_t tid,uint64_t ctx,uint32_t handle,uint32_t sc,
                        const Argument *arguments,uint32_t count,Layout &layout,uint8_t (&message)[40])
{
    const uint32_t inputs=(sc>>16)&255,outputs=(sc>>8)&255;
    if(!staging||capacity<Page||capacity>MaximumBuffer||(capacity&(Page-1))||!cpu_virtual||
       (cpu_virtual&(Page-1))||(dsp_dma&(Page-1))||(dsp_dma>>32)>15||
       (dsp_dma&0xffffffffULL)+capacity>0x100000000ULL||cpu_virtual>UINT64_MAX-capacity||
       !ctx||(ctx&63)>2||!(ctx>>16)||(sc>>29)||(sc&255)||
       inputs+outputs!=count||count>MaximumArguments||(count&&!arguments))return false;
    Layout planned={};planned.count=count;planned.input_count=inputs;
    planned.metadata_bytes=40*count+MetadataTail;
    uint64_t cursor=(planned.metadata_bytes+Alignment-1)&~uint64_t(Alignment-1);
    const uint64_t staging_at=uintptr_t(staging);
    const uint64_t message_at=uintptr_t(message);
    if(staging_at>UINT64_MAX-capacity||message_at>UINT64_MAX-40||
       overlap(staging_at,capacity,message_at,40))return false;
    const uint8_t *input[MaximumArguments]={};
    for(uint32_t i=0;i<count;++i){
        const auto &arg=arguments[i];planned.length[i]=arg.bytes;
        if(i<inputs&&arg.bytes){
            const uint64_t input=uintptr_t(arg.input);
            if(!input||input>UINT64_MAX-arg.bytes||overlap(input,arg.bytes,staging_at,capacity))return false;
        }else if(i>=inputs&&arg.input)return false;
        if(!arg.bytes)continue;
        cursor=(cursor+Alignment-1)&~uint64_t(Alignment-1);
        if(cursor>capacity||arg.bytes>capacity-cursor)return false;
        planned.offset[i]=uint32_t(cursor);cursor+=arg.bytes;
        if(i<inputs)input[i]=arg.input;
    }
    planned.used_bytes=uint32_t(cursor);
    const uint64_t mapped=(cursor+Page-1)&~uint64_t(Page-1);
    if(mapped>capacity||mapped<Page)return false;
    planned.mapped_bytes=uint32_t(mapped);planned.cpu_virtual=cpu_virtual;
    planned.dsp_dma=dsp_dma;planned.context=ctx;
    for(uint32_t i=0;i<planned.mapped_bytes;++i)staging[i]=0;
    for(uint32_t i=0;i<count;++i){
        const uint32_t size=planned.length[i],offset=planned.offset[i];
        uint8_t *arg=staging+16*i,*list=staging+16*count+8*i,*page=staging+24*count+16*i;
        put64(arg,size?cpu_virtual+offset:0);put64(arg+8,size);
        put32(list,size?1:0);put32(list+4,i);
        if(size){
            put64(page,(dsp_dma+offset)&~uint64_t(Page-1));
            put64(page+8,((uint64_t(offset&(Page-1))+size+Page-1)&~uint64_t(Page-1)));
            if(i<inputs)for(uint32_t j=0;j<size;++j)staging[offset+j]=input[i][j];
        }
    }
    put32(message,pid);put32(message+4,tid);put64(message+8,ctx);
    put32(message+16,handle);put32(message+20,sc);put64(message+24,dsp_dma);put64(message+32,mapped);
    layout=planned;return true;
}
static inline bool metadata_intact(const uint8_t *staging,uint32_t available,const Layout &layout){
    if(!staging||layout.count>MaximumArguments||layout.input_count>layout.count||
       layout.mapped_bytes<Page||layout.mapped_bytes>MaximumBuffer||(layout.mapped_bytes&(Page-1))||
       layout.mapped_bytes>available||layout.metadata_bytes>layout.mapped_bytes||
       layout.metadata_bytes!=40*layout.count+MetadataTail)return false;
    for(uint32_t i=0;i<layout.count;++i){
        const uint32_t size=layout.length[i],offset=layout.offset[i];
        if(offset>layout.mapped_bytes||size>layout.mapped_bytes-offset)return false;
        const uint8_t *arg=staging+16*i,*list=staging+16*layout.count+8*i,*page=staging+24*layout.count+16*i;
        if(get64(arg)!=(size?layout.cpu_virtual+offset:0)||get64(arg+8)!=size||
           get32(list)!=(size?1u:0u)||get32(list+4)!=i)return false;
        const uint64_t page_address=size?((layout.dsp_dma+offset)&~uint64_t(Page-1)):0;
        const uint64_t page_bytes=size?((uint64_t(offset&(Page-1))+size+Page-1)&~uint64_t(Page-1)):0;
        if(get64(page)!=page_address||get64(page+8)!=page_bytes)return false;
    }
    return true;
}
enum class Reply { Malformed,Foreign,Final,Early,Signal,Notification };
struct Result { uint64_t context; int32_t status; uint32_t flags,early_us,notification_pid,notification_status; };
static inline Reply reply(const uint8_t *wire,uint32_t bytes,uint64_t expected,Result &result){
    result={};if(!wire)return Reply::Malformed;
    if(bytes==8)return Reply::Signal;
    if(bytes!=16&&bytes!=24)return Reply::Malformed;
    const uint64_t ctx=get64(wire);result.context=ctx;
    if(ctx==0xabcdabcdULL){
        if(bytes!=24||get32(wire+8)!=4||get32(wire+16)>4)return Reply::Malformed;
        result.notification_pid=get32(wire+12);result.notification_status=get32(wire+16);
        return Reply::Notification;
    }
    if(!expected||(expected&63)>2||!(expected>>16))return Reply::Malformed;
    if((ctx&~3ULL)!=(expected&~3ULL)||(ctx&3)==3)return Reply::Foreign;
    result.status=int32_t(get32(wire+8));
    if(bytes==24){
        result.flags=get32(wire+12);result.early_us=get32(wire+16);
        if(get32(wire+20)!=2||result.flags>3)return Reply::Malformed;
    }
    // An early hint is never completion and cannot release or recycle DMA.
    return result.flags==0||result.flags==3 ? Reply::Final : Reply::Early;
}
}
#endif
