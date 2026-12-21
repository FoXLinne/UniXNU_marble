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
    bool powered(){
        return (cc.read(0x131dc)&0x80000003u)==0x80000000u &&
               (cc.read(0x15018)&0x80000001u)==1;
    }
    bool consumersOff(){
        if(!powered())return false;
        for(unsigned i=5;i<12;++i)
            if((cc.read(MarbleReceiverSurvey::offsets[i])&0x80000001u)!=0x80000000u)return false;
        return true;
    }
    uint32_t read(unsigned r){return cc.read(r);}
    void write(unsigned r,uint32_t v){cc.write(r,v);}
    void delayUs(unsigned us){cc.delayUs(us);}
};
// MCLK0 uses XO. Unrelated CPHY consumers must remain gated. The lease
// checks its own branches before programming roots, then releases them
// before parent PLL restore. Requiring them off during release would fail.
constexpr unsigned receiverPeers[]={0x15100,0x150fc,0x15140,0x15168,0x15188,0x151a8};
struct CameraRootIo {
    CameraPllIo &parent;
    bool exclusive(){return parent.exclusive();}
    bool receiverReady(){
        if(!parent.powered() || !parent.votesReady(192) ||
           (read(0)&0x80000105)!=0x80000005 || read(4)!=1 ||
           read(0x18)!=0x8407)return false;
        for(auto reg:receiverPeers)if((parent.cc.direct(parent.cc.peer(reg))&0x80000001u)!=0x80000000u)return false;
        return true;
    }
    uint32_t read(unsigned r){return parent.read(r);}
    void write(unsigned r,uint32_t v){parent.write(r,v);}
    void delayUs(unsigned us){parent.delayUs(us);}
};
// This lease owns only the CAMCC fabric branches. No CPAS register,
// power-domain, BCM, GCC, SMMU, slow AHB or CORE_AHB writes.
struct CameraFabricIo {
    CameraRootIo &root;
    bool exclusive(){return root.exclusive();}
    uint32_t read(unsigned r){return root.read(r);}
    void write(unsigned r,uint32_t v){root.write(r,v);}
    void delayUs(unsigned us){root.delayUs(us);}
    bool receiverReady(){
        if(!root.receiverReady() || read(0x131f0) || read(0x10034) || read(0x10038))
            return false;
        for(auto r:MarbleReceiverClocks::fabricPeers)
            if((read(r)&0x80000001u)!=0x80000000u)return false;
        return true;
    }
};
struct CameraAxiIo {
    CameraWindow &window;
    CameraFabricIo &fabric;
    uint32_t read(unsigned r){return CameraWindow::read(&window,r);}
    void write(unsigned r,uint32_t v){CameraWindow::write(&window,r,v);}
    void delayUs(unsigned us){IODelay(us);}
    bool ready(){
        return fabric.exclusive() && fabric.receiverReady() &&
               read(0x36004)==1 && read(0x36020)==1 &&
               fabric.read(0x131b4)==0x80000000u;
    }
};
template<class Sensor>
bool cameraReceiverTrial(CameraClockIo &cc,unsigned requested,CameraWindow &gccWindow,Sensor &sensor) {
    (void)sensor;
    bool captureClean=true;
    const volatile uint32_t *gcc=gccWindow.va;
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
    if(requested>=5) {
        d[57]=1;
        for(unsigned i=0;i<6;++i)d[58+i]=cc.direct(cc.peer(receiverPeers[i]));
        constexpr unsigned cpas[]={0x13164,0x131f0,0x1316c,0x131ac,
                                  0x10034,0x10038,0x10018,0x1001c,0x13194,0x13198};
        for(unsigned i=0;i<10;++i)d[64+i]=cc.read(cpas[i]);
        if(marble_camera_resources[14]!=0x41e00 || marble_camera_resources[15]!=0x42200)return true;
        constexpr unsigned rails[]={0x41e00,0x41e04,0x42200,0x42204};
        for(unsigned i=0;i<8;++i){
            Reply reply;
            if(!fetch(io,l,rails[i%4],reply)){d[82]=reply.error;return reply.error!=6 && reply.error!=7;}
            d[74+i]=reply.value;
            if(i>=4 && d[74+i]!=d[70+i])return true;
        }
        d[57]=2;
        if(requested>=6) {
            d[100]=1;
            // Match both raw system46 snapshots, including the VRM flag.
            constexpr uint32_t required[]={0x80000370,0x80000001,0x800004b0,0x80000001};
            for(unsigned i=0;i<4;++i)
                if(d[74+i]!=required[i] || d[78+i]!=required[i])return true;
            // No access to CPAS, PHY or IFE registers in this clock test.
            if(d[68] || d[69] || d[65])return true;
            d[100]=2;
        }
    }
    constexpr unsigned gccRegs[]={0x36004,0x36010,0x36018,0x36020};
    if(requested>=7){
        using namespace MarbleReceiverClocks;
        d[116]=1;
        for(unsigned i=0;i<4;++i)d[117+i]=gcc[gccRegs[i]/4];
        for(unsigned i=0;i<12;++i)d[121+i]=cc.read(fabricPeers[i]);
        d[133]=cc.read(0x131b4);
        for(unsigned i=0;i<4;++i)if(d[117+i]==UINT32_MAX)return true;
        for(unsigned i=0;i<12;++i)if((d[121+i]&(off|1))!=off)return true;
        if(d[64]!=0x80000220 || d[66]!=d[64] || d[67]!=d[64] ||
           d[70]!=off || d[71] || d[72]!=off || d[73])return true;
        d[116]=2;
    }
    MxcVote<CameraRscIo> vote(io,l,d);
    auto release=[&](){return vote.restore() || vote.restore();};
    if(!pllIo.votesReady(MarbleReceiverPll::minMxcLevel)){
        if(requested<4 || cc.read(0)!=0x100 || cc.read(4) || cc.read(0x18)!=1)return true;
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
    if(ok && requested>=5) {
        CameraRootIo rootIo{pllIo};
        MarbleReceiverClocks::Lease<CameraRootIo> roots(rootIo);
        d[57]=3;
        const bool gates=requested>=6;
        CameraFabricIo fabricIo{rootIo};
        using namespace MarbleReceiverClocks;
        Lease<CameraFabricIo,2,3> fabric(fabricIo,fabricRoots,fabricGates);
        const bool fabricOn=requested>=7;
        CameraAxiIo axiIo{gccWindow,fabricIo};
        MarbleCameraAxi::Lease<CameraAxiIo> axi(axiIo);
        const bool trial=requested>=9;
        const bool axiOk=!trial || axi.enable();
        if(trial)d[157]=axiOk?2:1;
        const bool fabricOk=axiOk && (!fabricOn || fabric.enable());
        if(fabricOn){
            d[134]=fabric.rootsHeld();d[135]=fabric.gatesHeld();
            if(fabricOk)d[116]=3;
        }
        const bool configured=fabricOk && roots.enable(gates);
        auto snapshotBus=[&](unsigned dest){
            for(unsigned i=0;i<2;++i){
                d[dest+2*i]=cc.read(fabricRoots[i].cmd);
                d[dest+2*i+1]=cc.read(fabricRoots[i].cmd+4);
            }
            for(unsigned i=0;i<3;++i)d[dest+4+i]=cc.read(fabricGates[i]);
        };
        if(fabricOn)snapshotBus(136);
        if(trial)for(unsigned i=0;i<2;++i)d[158+i]=axiIo.read(MarbleCameraAxi::reg[i]);
        if(gates) {
            d[101]=roots.gatesHeld();
            for(unsigned i=0;i<7;++i)d[102+i]=cc.read(MarbleReceiverClocks::gates[i]);
            if(configured)d[100]=3;
        }
        d[83]=roots.rootsHeld();
        for(unsigned i=0;i<4;++i){
            d[84+i]=cc.read(cmd[i]);d[88+i]=cc.read(cmd[i]+4);
        }
#if MARBLE_CAMERA_RAW
        if(requested>=11 && configured && d[158]==0x111 && d[159]==0x111)
            captureClean=selectedDma->pair(sensor);
#endif
        const bool rootsReleased=roots.restore() || roots.restore();
        if(!rootsReleased){
            if(trial && !axi.restore())(void)axi.restore();
            return false;
        }
        for(unsigned i=0;i<4;++i){
            d[92+i]=cc.read(cmd[i]);d[96+i]=cc.read(cmd[i]+4);
        }
        if(gates){
            for(unsigned i=0;i<7;++i)d[109+i]=cc.read(MarbleReceiverClocks::gates[i]);
            if(configured)d[100]=4;
        }
        if(fabricOn){
            const bool fabricReleased=fabric.restore() || fabric.restore();
            if(trial){
                if(!axi.restore() && !axi.restore())return false;
                if(axiOk && configured && fabricReleased)d[157]=MarbleCameraAxi::done;
            }
            if(!fabricReleased)return false;
            snapshotBus(143);
            d[150]=cc.read(0x10034);d[151]=cc.read(0x10038);d[152]=cc.read(0x131f0);
            for(unsigned i=0;i<4;++i)d[153+i]=gcc[gccRegs[i]/4];
            if(fabricOk)d[116]=4;
        }
        if(configured)d[57]=4;
    }
    if(!pll.restore() && !pll.restore())return false;
    d[22]=cc.read(0);d[23]=cc.read(4);
    if(!release())return false;
    if(ok)d[0]=10;
    if(!captureClean)return false;
    // Inspect shared bandwidth only after all local clocks and voltage
    // requests have been restored. TCS0 is still locked, with no active vote.
    if(requested==10 && ok && d[157]==MarbleCameraAxi::done && d[1]==0x20700 &&
       marble_camera_bcm[0]==2){
        MarbleCameraBcm::slots(marble_camera_bcm,[&](unsigned r){return io.read(r);});
        return MarbleCameraBcm::observe(marble_camera_bcm,
            [&](unsigned addr,uint32_t &raw,uint32_t &status){
                Reply r;
                fetch(io,l,addr,r);
                raw=r.value;status=r.status;
                return r.error;
            });
    }
    return true;
}
