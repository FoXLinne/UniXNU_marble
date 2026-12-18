// SPDX-License-Identifier: BSD-2-Clause-Patent
// Serialized worker only. Share physical resource ownership and rollback,
// keeping the call and CoreAudio graphs, permissions and counters separate.
template<class Owner,class Graph>
static bool vgWithMics(Owner &owner,volatile uint32_t *p,volatile uint32_t *f,Graph graph,
                       const marble_voice::MicPath &path=marble_voice::kCallPath) {
    using namespace marble_voice;
    auto *d=owner.stats;
    if (!d[0] || !owner.current()) return true;
    if (d[1] && !d[28]) return false;
    for (unsigned i=2;i<48;++i) d[i]=0;
    for (unsigned i=0;i<24;++i) p[i]=0;
    for (unsigned i=0;i<10;++i) f[i]=0;
    d[1]=d[1]+1;d[2]=1;
    unsigned held=0;
    bool uncertain=false,safe=true;
    auto resource=[&](unsigned item,bool acquire) {
        uint8_t packet[96]={};uint32_t detail=0;
        const unsigned n=resourcePacket(packet,sizeof packet,++token,item,acquire);
        const int rc=vgExchange(packet,n,acquire?AR_OP_PRM_REQUEST:AR_OP_PRM_RELEASE,item,detail);
        d[36+item+(acquire?0:3)]=uint32_t(rc);
        if (rc==kUncertain) uncertain=true;
        if (rc) {d[3]=EIO;return false;}
        if (acquire) {held|=1u<<item;d[4]=held;}
        else {held&=~(1u<<item);d[5]=d[5]|(1u<<item);}
        return true;
    };
    auto attach=[&]() {
        VgBanks b;
        if (!owner.current() || !b.open()) {d[3]=ENXIO;return;}
        d[9]=1;d[2]=2;
        VaGate gate={};
        if (gate.enter(b.va,native_xigua_mic_clocks[p==native_xigua_input_ports?1:2])) {
            d[10]=1;d[2]=3;
            vgMicDelay(20);
            uint32_t swr[40]={},codec[16]={};
            const bool clean=swrIdentify(b.swr,b.va,tlmm,b.lpi,b.slew,marble_wcn_power_owners()!=0,
                    vgMicDelay,swr,swr+24,true,true,codec,[&](auto &io) {
                d[2]=4;
                MicPorts<Window,decltype(io)> route{b.tx,io,p,nullptr,nullptr,path};
                MicFront<decltype(io)> front{io,f};
                MicFrame<decltype(io)> frame{io,native_xigua_mic_frames[p==native_xigua_input_ports?1:2]};
                auto current=[&](){return owner.current() && io.ready();};
                // Keep the decimators muted throughout initialization.
                if (current() && route.clocks() && current() && front.bootstrap()) {
                    d[15]=1;d[2]=5;
                    if (current() && frame.idle() && front.set(0x3405,0xf0,0) &&
                        route.connect(true) && current() && frame.start()) {
                        p[18]=1;d[14]=1;d[2]=6;
                        if (front.start(current,path.count==1)) {
                            d[16]=1;d[2]=7;
                            owner.path=&path;owner.tx=&b.tx;owner.swr=&b.swr;owner.validSlot=io.slot;
                            owner.lpi=&b.lpi;owner.edits=&route.macro;owner.corners=route.corner;
                            owner.link=native_xigua_mic_link[p==native_xigua_input_ports?1:2];
                            for (unsigned i=0;i<24;++i) owner.link[i]=0;
                            owner.biased=vgMs();d[32]=owner.biased-owner.began;
                            if (current()) {
                                d[17]=1;
                                safe=graph();
                                d[34]=safe;
                            }
                            owner.mute();
                            owner.tx=nullptr;owner.swr=nullptr;owner.lpi=nullptr;
                            owner.edits=nullptr;owner.corners=nullptr;owner.link=nullptr;
                        }
                    }
                }
                if (!d[17] && !d[3]) d[3]=owner.current()?EIO:ECANCELED;
                d[42]=io.bus.read(0x200);d[43]=io.bus.read(0x1090);
                d[44]=io.bus.read(0x1200);d[45]=io.bus.read(0x1300);
                const bool idleBank=frame.stop();
                d[23]=front.release();
                if (!idleBank) d[3]=EIO;
                p[19]=io.bus.read(0x200);
                d[24]=route.release() && idleBank;p[20]=p[18] && p[17] && !(p[19]&~6u);
                if (!d[23] || !d[24]) d[3]=EIO;
            });
            d[11]=swr[0];d[12]=swr[11];d[13]=codec[12];
            d[25]=swr[39];d[26]=clean;d[46]=swr[18];d[47]=codec[15];
            p[21]=swr[21];p[22]=swr[39];p[23]=p[20] && clean && swr[39]==2;
            if (!clean || swr[39]!=2) d[3]=EIO;
        } else d[3]=EBUSY;
        d[27]=gate.leave(b.va);
        if (!d[27]) {d[3]=EIO;safe=false;}
    };
    if (resource(Macro,true) && resource(Codec,true) && resource(TxClock,true)) {
        d[8]=1;
        attach();
    }
    // No PRM release may run after loss of DSP ownership. Children first.
    for (unsigned j=3;safe && !uncertain && j;--j) {
        const unsigned item=j-1;
        if ((held&(1u<<item)) && !resource(item,false)) break;
    }
    d[6]=held;d[7]=uncertain;d[28]=safe && !held && !uncertain;
    d[33]=vgMs()-owner.began;d[35]=d[18] && d[19] && d[23] && d[24] &&
           d[25]==2 && d[26] && d[27] && d[28] && !d[3];
    if (d[17]) d[2]=10;
    return d[28];
}
static bool vgDuplex(HandsetContext &owner,marble_voice::Media &media,
                     volatile uint64_t *region,uint32_t *audit) {
    auto *d=owner.stats;
    if (!d[0] || !owner.duplex() || !owner.current()) return true;
    if (d[1] && (!d[28] || !d[23] || !d[24] || !d[26] || !d[27] || !d[34])) return false;
    bool safe=vgWithMics(owner,native_xigua_live_ports,native_xigua_live_front,[&]() {
        return vgForte(vgDual,region,native_xigua_session,audit,nullptr,&media);
    });
    d[35]=d[35] && native_xigua_session[3];
    return safe;
}
