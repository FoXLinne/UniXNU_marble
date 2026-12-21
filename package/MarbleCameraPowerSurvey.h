// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "GeniI2c.h"

// PM8008J read transactions only. No write payloads, scans, resets or bus
// recovery on the bus shared with the USB repeater. Leave GSI/DMA alone.
namespace MarbleCameraPowerSurvey {
constexpr unsigned offsets[]={GENI_FW_REVISION,GENI_IF_DISABLE,GENI_CLK_CFG,
    GENI_SCL_COUNTERS,GENI_DMA_MODE,0xe18,0x40,0x908,0x800,GENI_RX_FIFO_STATUS,
    GENI_M_IRQ_STATUS,GENI_TX_WATERMARK};
constexpr unsigned saved[]={GENI_SE_IRQ_EN,GENI_M_IRQ_EN,GENI_TX_PACK0,GENI_TX_PACK1,
    GENI_RX_PACK0,GENI_RX_PACK1,GENI_BYTE_GRAN,GENI_TX_WATERMARK,GENI_TX_LEN,GENI_RX_LEN};
constexpr unsigned queries[][2]={{12,0x104},{12,0x105},{12,0x950},
    {13,0x4046},{13,0x4146},{13,0x4246},{13,0x4346},{13,0x4446},{13,0x4546},{13,0x4646},
    {13,0x4308},{13,0x4408},{13,0x4340},{13,0x4341},{13,0x4440},{13,0x4441}};
// M_RX_IRQ is latched on this board even before the first command. Never
// acknowledge a pre-existing RX notification or treat it as data in a FIFO.
constexpr uint32_t rxNotice=1u<<7;
inline bool idle(const volatile uint32_t *s) {
    return ((s[0]>>8)&255)==GENI_PROTO_I2C && !s[1] && (s[2]&1) && s[3] &&
        !(s[4]&1) && !(s[5]&15) && !(s[6]&0x1001) && (s[7]&3)==3 &&
        !(s[8]&0xfffffff) && !(s[9]&0x1ffffff) && !(s[10]&~rxNotice) && !s[11];
}
template<class Delay> void inspect(GeniIo io,Delay delay,volatile uint32_t *out) {
    auto rd=[&](unsigned reg){return io.read(io.ctx,reg);};
    auto wr=[&](unsigned reg,unsigned value){io.write(io.ctx,reg,value);};
    out[0]=1;
    for (unsigned pass=0;pass<2;++pass) {
        for (unsigned i=0;i<12;++i) out[4+i]=rd(offsets[i]);
        if (!idle(out+4)) return;
        delay(20);
    }
    uint32_t backup[10];
    for (unsigned i=0;i<10;++i) backup[i]=rd(saved[i]);
    // Poll only, never deliver a new IRQ to a resident owner.
    if ((rd(0x40)&0x1001) || (rd(GENI_M_IRQ_STATUS)&~rxNotice) || (rd(0x908)&3)!=3) return;
    out[0]=2;
    wr(GENI_SE_IRQ_EN,backup[0]&~GENI_SE_M_IRQ_EN);
    wr(GENI_M_IRQ_EN,GENI_M_IRQ_WANTED);
    wr(GENI_TX_PACK0,0x7f8fe);wr(GENI_TX_PACK1,0xffefe);
    wr(GENI_RX_PACK0,0x7f8fe);wr(GENI_RX_PACK1,0xffefe);
    wr(GENI_BYTE_GRAN,0);
    GeniI2c bus={};bus.io=io;
    for (unsigned i=0;i<16;++i) {
        const unsigned r=queries[i][1];
        const uint8_t addr[]={uint8_t(r>>8),uint8_t(r)};
        bus.address=uint8_t(queries[i][0]);
        if ((rd(0x40)&0x1001) || (rd(0x908)&3)!=3 ||
            geni_i2c_start_read_bytes(&bus,addr,2,1)) break;
        for (unsigned p=0;p<3 && geni_i2c_busy(&bus);++p) {
            for (unsigned n=0;n<500 && geni_i2c_busy(&bus);++n) {
                const uint32_t irq=rd(GENI_M_IRQ_STATUS)&~rxNotice;
                if (irq) {
                    wr(GENI_M_IRQ_CLEAR,irq);
                    if (geni_i2c_event(&bus,irq)!=GeniPending) break;
                }
                delay(5);
            }
            if (geni_i2c_busy(&bus)) geni_i2c_timeout(&bus);
        }
        if (bus.error || geni_i2c_busy(&bus)) break;
        out[16+i]=bus.data;out[1]=i+1;
        delay(10);
    }
    out[2]=bus.error;out[3]=bus.error_status;
    bool restored=true;
    for (unsigned i=10;i--;) {
        wr(saved[i],backup[i]);
        if (rd(saved[i])!=backup[i]) restored=false;
    }
    out[0]=restored && !(rd(0x40)&0x1001) && (rd(0x908)&3)==3 ? (out[1]==16?4:3) : 5;
}
}
