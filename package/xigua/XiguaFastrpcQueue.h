/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_FASTRPC_QUEUE_H
#define XIGUA_FASTRPC_QUEUE_H
#include <stdint.h>

// Exactly one producer (the ADSP transport thread) and one consumer (PCM
// owner). Tickets are never reset while either can run, including between
// RPC generations. A late retired reply therefore cannot corrupt a new queue.
struct VoiceRpcMessage { uint32_t bytes; uint8_t data[100]; };
struct XiguaFastrpcQueue {
    uint32_t written, read, overflow;
    VoiceRpcMessage slots[4];
};
static inline bool xigua_fastrpc_push(XiguaFastrpcQueue &q,const uint8_t *data,uint32_t bytes)
{
    const uint32_t written=__atomic_load_n(&q.written,__ATOMIC_RELAXED);
    const uint32_t read=__atomic_load_n(&q.read,__ATOMIC_ACQUIRE);
    if(!data||!bytes||bytes>100||uint32_t(written-read)>=4){
        __atomic_store_n(&q.overflow,1u,__ATOMIC_RELEASE);return false;
    }
    auto &slot=q.slots[written&3];slot.bytes=bytes;
    for(uint32_t i=0;i<bytes;++i)slot.data[i]=data[i];
    __atomic_store_n(&q.written,written+1,__ATOMIC_RELEASE);return true;
}
static inline bool xigua_fastrpc_pop(XiguaFastrpcQueue &q,VoiceRpcMessage &message)
{
    const uint32_t read=__atomic_load_n(&q.read,__ATOMIC_RELAXED);
    if(read==__atomic_load_n(&q.written,__ATOMIC_ACQUIRE))return false;
    const auto &slot=q.slots[read&3];message=slot;
    __atomic_store_n(&q.read,read+1,__ATOMIC_RELEASE);return true;
}
#endif
