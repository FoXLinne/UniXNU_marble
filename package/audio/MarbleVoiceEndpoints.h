// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from unixnu-xigua cba129f kernel/audio/XiguaVoiceGraphProbe.inc,
// voiceEndpointConfiguration and voiceHandsetCall. Only SET_CFG is allowed.
// Forte supplies frame size and power parameters. The dual-mic handset
// overlay overrides the default TX hardware media format at runtime.
#pragma once
#include "MarbleVoiceGraph.h"
namespace marble_voice {
constexpr unsigned kEndpointFirst=22, kEndpointLast=26;
// lpass_cdc_tx_macro_get_channel_map returns the active decimator mask.
constexpr unsigned kDualMask=(1u<<1)|(1u<<3);
// Same CB_FSR bits as shared/sources/ArmSmmu4K/ArmSmmu4KProgram.c.
constexpr uint32_t dmaFaults(uint32_t fsr) { return fsr&0xc00001feu; }
// Forte handset ACDB tag 0xc0000040, key 0xe0000000 = slot mask 7.
// The splitter feeds mux input port 2. Preserve the third slot supplied
// by the separate group stream on port 4, even when that stream is idle.
static inline unsigned slotRoute(uint8_t *out,unsigned size,unsigned txn) {
    constexpr uint32_t config[]={
        0,0,0,112,
        0x4006,0x080011bd,52,0,3,
        2,0,1,0, 2,1,1,1, 4,0,1,2, 0,
        0x4006,0x080011be,24,0,1,1,(31u<<16)|32u,3,(2u<<16)|1u,3
    };
    static_assert(sizeof config==128,"invalid mux block");
    return encode(out,size,AR_APM_IID,txn,AR_OP_SET_CFG,config,sizeof config);
}
static inline unsigned selectInterface(uint8_t *out,unsigned capacity,const uint8_t *source,
                                       unsigned length,unsigned txn,bool mic,bool dual=false) {
    GprPacket p={};
    if (!out || !source || !txn || length>GPR_MAX_PACKET ||
        gpr_decode(source,length,&p)!=GprOk || p.size!=length || p.opcode!=AR_OP_SET_CFG ||
        p.token!=txn || p.src_domain!=GPR_DOMAIN_APPS || p.dst_domain!=GPR_DOMAIN_ADSP ||
        p.dst_port!=AR_APM_IID || p.src_port!=kPort || p.payload_bytes<16 ||
        word(p.payload) || word(p.payload+4) || word(p.payload+8) ||
        word(p.payload+12)!=p.payload_bytes-16) return 0;
    const unsigned expected=mic?AR_IID_MIC_DMA:AR_IID_SPEAKER_I2S;
    const unsigned pid=mic?0x08001063:0x0800101b;
    uint32_t result[20]={};
    unsigned at=16;
    while (at<p.payload_bytes) {
        const unsigned remaining=p.payload_bytes-at;
        const uint8_t *b=p.payload+at;
        if (remaining<16 || word(b)!=expected || word(b+12)) return 0;
        const unsigned size=word(b+8);
        if (size>remaining-16 || (size&7)) return 0;
        if (word(b+4)==pid) {
            if (result[3] || size!=(mic?16u:32u)) return 0;
            result[3]=16+size;
            __builtin_memcpy(result+4,b,result[3]);
            result[4]=mic?0x43af:0x428f;
            if (mic) {
                if (result[8]!=1 || result[9]!=4 || result[10]!=(dual?kDualMask:1) || result[11]) return 0;
            } else {
                // Tertiary TDM, four 32-bit slots. The voice profile feeds
                // three channels at 96 kHz. Never change the two-channel PCM route.
                if (result[8] || result[9]!=2 || result[10]!=0x10001 ||
                    result[11]!=3 || result[12]!=0x200004) return 0;
                result[11]=7;
            }
        }
        at+=16+size;
    }
    if (!result[3]) return 0;
    if (mic && dual) {
        // TX3, 48 kHz, S16_LE, DEC1 and DEC3. The ACDB default for
        // this hardware endpoint is mono even on the two-mic graph.
        const uint32_t format[]={0x43af,0x08001017,12,0,48000,(2u<<16)|16u,1,0};
        __builtin_memcpy(result+12,format,sizeof format);
        result[3]+=sizeof format;
    }
    return encode(out,capacity,AR_APM_IID,txn,AR_OP_SET_CFG,result,16+result[3]);
}
static inline unsigned endpoint(uint8_t *out,unsigned capacity,unsigned txn,unsigned step,bool dual=false,unsigned sub=0) {
    if (sub>1) return 0;
    const uint32_t vsid=sub?kSecondaryVsid:kPrimaryVsid;
    if (!out || !txn || step<kEndpointFirst || step>kEndpointLast) return 0;
    if (step<=23) {
        uint8_t source[GPR_MAX_PACKET]={};
        const bool mic=step==23;
        const ArFormat rx={96000,32,3}, tx={48000,16,uint16_t(dual?2:1)};
        const unsigned n=mic?ar_config_mic_device(source,sizeof source,kPort,txn,&tx,dual?kDualMask:1):
                             ar_config_marble_tdm_device(source,sizeof source,kPort,txn,&rx);
        return selectInterface(out,capacity,source,n,txn,mic,dual);
    }
    const uint32_t channels[]={0,0,0,24,4,0x08001310,8,0,vsid,dual?2u:1u};
    // Only the device post-processing MFCs run at 48 kHz. Instance 48ba
    // retains the stock 96 kHz conversion and the TDM endpoint keeps 3 slots.
    const uint32_t mfc[]={0,0,0,64,
        0x41dd,0x08001024,12,0,48000,(2u<<16)|32u,(2u<<16)|1u,0,
        0x465b,0x08001024,12,0,48000,(2u<<16)|32u,(2u<<16)|1u,0};
    const uint32_t keys[]={0,0,0,48,4,0x0800116b,32,0,vsid,3,
                           0x08001166,3,0x080011b6,0,0x08001167,0};
    const auto *data=step==24?channels:(step==25?mfc:keys);
    return encode(out,capacity,AR_APM_IID,txn,AR_OP_SET_CFG,data,16+data[3]);
}
}
