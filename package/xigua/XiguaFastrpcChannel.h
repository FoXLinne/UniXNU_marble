/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_FASTRPC_CHANNEL_H
#define XIGUA_FASTRPC_CHANNEL_H
#include <stdint.h>
struct XiguaFastrpcChannelState {
    uint32_t requested,registered,ready,ever_ready,disconnected,messages,maximum_bytes,bad_bytes;
};
static inline void xigua_fastrpc_channel_state(XiguaFastrpcChannelState &state,bool up)
{
    if(up){
        __atomic_store_n(&state.ever_ready,1u,__ATOMIC_RELEASE);
        __atomic_store_n(&state.ready,1u,__ATOMIC_RELEASE);
    }else{
        __atomic_store_n(&state.ready,0u,__ATOMIC_RELEASE);
        if(__atomic_load_n(&state.ever_ready,__ATOMIC_ACQUIRE))
            __atomic_store_n(&state.disconnected,1u,__ATOMIC_RELEASE);
    }
}
static inline void xigua_fastrpc_channel_receive(XiguaFastrpcChannelState &state,const void *data,uint32_t bytes)
{
    if(!data||!bytes||bytes>100){__atomic_fetch_add(&state.bad_bytes,1u,__ATOMIC_RELAXED);return;}
    // No RPC was issued at this checkpoint. Count, never dereference a DSP context.
    __atomic_fetch_add(&state.messages,1u,__ATOMIC_RELAXED);
    uint32_t maximum=__atomic_load_n(&state.maximum_bytes,__ATOMIC_RELAXED);
    while(bytes>maximum&&!__atomic_compare_exchange_n(&state.maximum_bytes,&maximum,bytes,false,
                                                    __ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
}
#endif
