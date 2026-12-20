// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in the delayed diagnostic worker. Mode 3 observes existing votes.
// Mode 4 temporarily requests MXC only for an idle PLL0.
struct CameraRscIo {
    CameraWindow &w;
    uint32_t read(unsigned off){return CameraWindow::read(&w,off);}
    void write(unsigned off,uint32_t v){CameraWindow::write(&w,off,v);}
    void delayUs(unsigned us){IODelay(us);}
};
struct CameraPllIo {
    CameraClockIo &cc;
    const MarbleTcs0 &lease;
    unsigned mxc,mmcx;
    bool exclusive(){return lease.acquired;}
    bool votesReady(unsigned minimum){return mxc>=minimum && mmcx>=48;}
    bool consumersOff(){
        if((cc.read(0x131dc)&0x80000003u)!=0x80000000u ||
           (cc.read(0x15018)&0x80000001u)!=1)return false;
        for(unsigned i=5;i<12;++i)
            if((cc.read(MarbleReceiverSurvey::offsets[i])&0x80000001u)!=0x80000000u)return false;
        return true;
    }
    uint32_t read(unsigned r){return cc.read(r);}
    void write(unsigned r,uint32_t v){cc.write(r,v);}
    void delayUs(unsigned us){cc.delayUs(us);}
};
bool cameraReceiverTrial(CameraClockIo &cc,bool allowVote) {
    using namespace MarbleCameraArc;
    auto *d=marble_receiver_probe;
    d[0]=1;
    if(marble_camera_power[45]!=MarbleReceiverSurvey::marker)return true;
    CameraWindow w;
    if(!w.open(0x17a20000,0x10000))return true;
    CameraRscIo io{w};
    MarbleTcs0 lease;
    if(!lease.acquired)return true;
    d[0]=2;d[1]=io.read(0);
    const QcomRscLayout l=qcom_rsc_layout(d[1]);
    d[2]=io.read(base+l.status);d[3]=io.read(base+l.control);
    d[4]=io.read(base+l.cmd_enable);d[5]=io.read(base+l.irq_status);
    if(d[1]==UINT32_MAX || ((d[1]>>16)&255u)>3)return true;
    unsigned levels[2]={};
    for(unsigned k=0;k<2;++k) {
        auto &res=receiverArc[k];
        if(res.address!=(k?mmcx:mxc) || res.level_count!=(k?6u:9u))return true;
        for(unsigned i=0;i<res.level_count;++i)d[24+10*k+i]=res.levels[i];
    }
    for(unsigned i=0;i<4;++i){
        d[0]=3+i;
        const unsigned k=i%2;
        Reply r;
        const auto &res=receiverArc[k];
        const bool ok=fetch(io,l,res.address,r);
        d[6+i]=r.value;d[10+i]=r.status;d[14]=r.error;
        if(!ok)return r.error!=6 && r.error!=7;
        if(i>=2 && d[6+i]!=d[6+k])return true;
        if(!level(res,r.value,levels[k]))return true;
        d[15+k]=levels[k];
    }
    d[0]=7;
    CameraPllIo pllIo{cc,lease,levels[0],levels[1]};
    constexpr unsigned cmd[]={0x1104c,0x15104,0x13000,0x13024};
    for(unsigned i=0;i<4;++i)d[50+i]=cc.read(cmd[i]);
    if(!pllIo.consumersOff())return true;
    MxcVote<CameraRscIo> vote(io,l,d);
    auto release=[&](){return vote.restore() || vote.restore();};
    if(!pllIo.votesReady(MarbleReceiverPll::minMxcLevel)){
        if(!allowVote || cc.read(0)!=0x100 || cc.read(4) || cc.read(0x18)!=1)return true;
        if(!vote.acquire())return release() && (d[47]&255)!=6 && (d[47]&255)!=7;
        pllIo.mxc=d[26];
    }
    MarbleReceiverPll::Pll<CameraPllIo> pll(pllIo);
    d[0]=8;
    const bool ok=pll.enable();
    d[17]=cc.read(0);d[18]=cc.read(4);d[19]=cc.read(0x10);
    d[20]=cc.read(0x14);d[21]=cc.read(0x18);
    d[54]=pll.progress();d[55]=pll.lastReg();d[56]=pll.lastValue();
    if(ok)d[0]=9;
    if(!pll.restore() && !pll.restore())return false;
    d[22]=cc.read(0);d[23]=cc.read(4);
    if(!release())return false;
    if(ok)d[0]=10;
    return true;
}
