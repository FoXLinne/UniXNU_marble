/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_VOICE_AMDB_LOAD_H
#define XIGUA_VOICE_AMDB_LOAD_H
#include <stdint.h>
#include "ShengGpr.h"

struct XiguaAmdbLoad {
    uint32_t error;
    uint64_t reference;
    bool valid;
};
enum XiguaAmdbLoadReply { XiguaAmdbLoadUnrelated, XiguaAmdbLoadMalformed, XiguaAmdbLoadComplete };

static inline uint32_t xigua_amdb_load_packet(uint8_t *wire, uint32_t capacity,
    uint32_t port, uint32_t token, uint32_t mid, uint64_t reference=0)
{
    if (!wire || !port || !token || !mid) return 0;
    // amdb_module_load_unload_t order is domain,error,count (not domain,count,error).
    const uint32_t payload[]={0,0,0,24, 2,0,1,mid,
                              uint32_t(reference),uint32_t(reference>>32)};
    GprPacket packet={};
    packet.src_domain=GPR_DOMAIN_APPS;packet.dst_domain=GPR_DOMAIN_ADSP;
    packet.src_port=port;packet.dst_port=3;packet.token=token;
    packet.opcode=reference?0x01001022:0x01001020;
    return gpr_encode(wire,capacity,&packet,payload,sizeof(payload));
}

static inline XiguaAmdbLoadReply xigua_amdb_load_reply(const GprPacket &packet,
    uint32_t port,uint32_t token,uint32_t mid,XiguaAmdbLoad &result)
{
    if(packet.src_domain!=GPR_DOMAIN_ADSP||packet.dst_domain!=GPR_DOMAIN_APPS||
       packet.src_port!=3||packet.dst_port!=port||packet.token!=token)
        return XiguaAmdbLoadUnrelated;
    result={};
    if(!packet.payload)return XiguaAmdbLoadMalformed;
    if(packet.opcode==GPR_OP_BASIC_RESULT){
        uint32_t words[2];
        if(packet.payload_bytes!=sizeof(words))return XiguaAmdbLoadMalformed;
        memcpy(words,packet.payload,sizeof(words));
        if(words[0]!=0x01001020||!words[1])return XiguaAmdbLoadMalformed;
        result.error=words[1];result.valid=true;return XiguaAmdbLoadComplete;
    }
    if(packet.opcode!=0x02001008||packet.payload_bytes!=24)return XiguaAmdbLoadMalformed;
    uint32_t words[6];memcpy(words,packet.payload,sizeof(words));
    if(words[0]!=2||words[2]!=1||words[3]!=mid)return XiguaAmdbLoadMalformed;
    result.error=words[1];result.reference=words[4]|(uint64_t(words[5])<<32);
    // Success must return a reference. Error plus a reference still owns it.
    if(!result.error&&!result.reference)return XiguaAmdbLoadMalformed;
    result.valid=true;return XiguaAmdbLoadComplete;
}
#endif
