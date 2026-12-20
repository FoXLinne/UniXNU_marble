/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_VOICE_AMDB_QUERY_H
#define XIGUA_VOICE_AMDB_QUERY_H
#include <stdint.h>
#include "ShengGpr.h"

struct XiguaAmdbVersion {
    uint32_t status, error, present, major, minor;
    bool valid, version;
};
enum XiguaAmdbReply { XiguaAmdbUnrelated, XiguaAmdbMalformed, XiguaAmdbComplete };

/* One MID per request keeps both packets below the existing128-byte RX limit.
 * Official amdb_api.h: param header16, domain/count8, one version entry32.
 * GET_CFG response: status4 followed by the same module parameter payload. */
static inline uint32_t xigua_amdb_query(uint8_t *wire, uint32_t capacity,
                                      uint32_t port, uint32_t token, uint32_t mid)
{
    if (!wire || !port || !token || !mid) return 0;
    const uint32_t payload[] = {0,0,0,56, 3,0x080013d6,40,0,
                               2,1, mid,0,0,0,0,0,0,0};
    GprPacket packet = {};
    packet.src_domain=GPR_DOMAIN_APPS; packet.dst_domain=GPR_DOMAIN_ADSP;
    packet.src_port=port; packet.dst_port=3; packet.token=token;
    packet.opcode=0x01001007;
    return gpr_encode(wire,capacity,&packet,payload,sizeof(payload));
}

static inline XiguaAmdbReply xigua_amdb_reply(const GprPacket &packet,
    uint32_t port, uint32_t token, uint32_t mid, XiguaAmdbVersion &result)
{
    if (packet.src_domain!=GPR_DOMAIN_ADSP || packet.dst_domain!=GPR_DOMAIN_APPS ||
        packet.src_port!=3 || packet.dst_port!=port || packet.token!=token)
        return XiguaAmdbUnrelated;
    result={};
    if (!packet.payload) return XiguaAmdbMalformed;
    if (packet.opcode==GPR_OP_BASIC_RESULT) {
        uint32_t fields[2];
        if (packet.payload_bytes!=sizeof(fields)) return XiguaAmdbMalformed;
        memcpy(fields,packet.payload,sizeof(fields));
        // GET_CFG uses its own response on success; basic-result is an error.
        if (fields[0]!=0x01001007 || !fields[1]) return XiguaAmdbMalformed;
        result.status=fields[1];result.valid=true;
        return XiguaAmdbComplete;
    }
    if (packet.opcode!=0x02001000 || packet.payload_bytes<4) return XiguaAmdbMalformed;
    memcpy(&result.status,packet.payload,4);
    if (packet.payload_bytes==4 && result.status) {
        result.valid=true;return XiguaAmdbComplete;
    }
    uint32_t fields[15];
    if (packet.payload_bytes!=sizeof(fields)) return XiguaAmdbMalformed;
    memcpy(fields,packet.payload,sizeof(fields));
    if (fields[1]!=3 || fields[2]!=0x080013d6 || fields[3]!=40 ||
        fields[5]!=2 || fields[6]!=1 || fields[7]!=mid || fields[9]>1)
        return XiguaAmdbMalformed;
    result.error=fields[8];result.present=fields[9];
    result.major=fields[10];result.minor=fields[11];
    result.valid=true;
    // Returned parameter error and command status qualify the entry together.
    result.version=!fields[0] && !fields[4];
    return XiguaAmdbComplete;
}
#endif
