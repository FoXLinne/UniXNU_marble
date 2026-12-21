// SPDX-License-Identifier: BSD-2-Clause-Patent
// TCS0 is shared with Wi-Fi. Do not hold the lock across sensor setup.
struct ModuleVio {
    volatile uint32_t *d;
    unsigned saved[3]={},changed=0;
    bool transact(bool enable){
        using namespace MarbleCameraArc;
        const unsigned address=cameraVio;
        d[11]=address;
        if(!enable && !changed)return true;
        MarbleTcs0 lock;
        CameraWindow win;
        if(!address || !lock.acquired || !win.open(0x17a20000,0x10000))return false;
        CameraRscIo io{win};
        if(io.read(0)!=0x20700)return false;
        const auto l=qcom_rsc_layout(io.read(0));
        auto get=[&](unsigned i,unsigned &out){
            Reply reply;
            if(!transfer(io,l,address+4*i,reply,Op::Read,address)){d[15]=reply.error;return false;}
            out=reply.value&0x7fffffff;return true;
        };
        auto put=[&](unsigned i,unsigned value){
            Reply reply;
            unsigned now=0;
            if(!transfer(io,l,address+4*i,reply,Op::Raise,address,value)){d[15]=reply.error;return false;}
            return get(i,now) && now==value;
        };
        if(enable){
            if(changed)return false;
            for(unsigned i=0;i<3;++i){
                unsigned repeat=0;
                if(!get(i,saved[i]) || !get(i,repeat) || saved[i]!=repeat)return false;
                d[12+i]=saved[i];
            }
            if((saved[0]!=1808 && saved[0]!=1800) || saved[2]!=7 || saved[1]>1)return false;
            if(saved[1])return true;
            changed=1;
            return put(1,1);
        }
        unsigned v=0;
        if(!get(1,v) || (v && (v!=1 || !put(1,0))))return false;
        changed=0;
        return true;
    }
};
struct ModuleGpio {
    CameraPins &pins;
    unsigned n;
    unsigned cfg=0,latch=0;
    bool held=false;
    bool claim(){
        cfg=pins.config(n);latch=pins.line(n)&2;
        if(held || (cfg!=1 && cfg!=0 && cfg!=0x201 && cfg!=0x200) ||
           pins.irqEnabled(n) || ((cfg&512) && latch))return false;
        held=true;pins.latch(n,0);pins.config(n,0x200);
        return pins.config(n)==0x200 && !(pins.line(n)&2);
    }
    bool high(){
        if(!held)return false;
        pins.latch(n,2);IODelay(100);return (pins.line(n)&2)!=0;
    }
    bool restore(){
        if(!held)return true;
        pins.latch(n,0);pins.config(n,cfg);pins.latch(n,latch);
        held=false;
        return pins.config(n)==cfg && (pins.line(n)&2)==latch;
    }
};
static RawDma moduleDma[3]={};
template<unsigned digital,unsigned analog>
void cameraModule(CameraPins &pins,const MarbleModules::Mode &m,volatile uint32_t *d){
    const bool wide=m.slot==0,front=m.slot==1;
    d[0]=1;d[2]=pins.config(m.reset);d[3]=pins.config(m.mclk);
    d[4]=pins.config(m.sda);d[5]=pins.config(m.sda+1);d[6]=pins.config(64);d[7]=pins.config(2);
    CameraWindow se,cc,gcc;
    if(!se.open(0x994000,0x4000) || !cc.open(MarbleCameraHardware::kCamCc,0x20000) ||
       !gcc.open(0x100000,0x64000))return;
    const unsigned mask=MarbleCameraSurvey::voteMask;
    if((gcc.va[0x62008/4]&mask)!=mask || (gcc.va[0x27610/4]>>31) ||
       !(gcc.va[0x36004/4]&1) || !(gcc.va[0x36020/4]&1) ||
       (pins.config(11)&0x23c)!=0x200 || (pins.line(11)&3)!=3 ||
       d[3]!=1 || pins.irqEnabled(m.mclk) || d[4]!=1 || d[5]!=1)return;
    d[0]=2;
    CameraI2c bus;
    if(!bus.prepare(se.va))return;
    CameraClockIo cio{cc.va,pins,m.mclk,m.phy};
    MarbleMacroClock::Clock<CameraClockIo> clock(cio);
    MarbleCameraRails::Macro<CameraI2c,digital,analog> rails(bus);
    MarbleMacroPins::Pins<CameraPins> lines(pins,m.sda,m.sda+1);
    MarbleModules::Sensor<decltype(lines)> sensor(lines,m,d);
    ModuleGpio reset{pins,m.reset},avdd{pins,64},dvdd{pins,2};
    ModuleVio vio{d};
    d[0]=3;
    if(rails.claim()){
        auto probe=[&](){
            d[0]=4;
            if(wide){if(!rails.enableLdo(6,2800))return;IODelay(10000);}
            if(!reset.claim())return;
            IODelay(m.slot==2?2000:1000);
            d[0]=5;
            if(wide){if(!avdd.claim() || !avdd.high())return;}
            else if(!rails.enableLdo(analog,2800))return;
            d[0]=6;
            if(wide){if(!dvdd.claim() || !dvdd.high())return;}
            else if(!rails.enableLdo(digital,front?1000:1200))return;
            d[0]=7;
            if(!vio.transact(true))return;
            IODelay(m.slot==2?2000:1000);
            d[0]=8;
            if(front){if(!reset.high())return;IODelay(2000);}
            if(!clock.enable())return;
            IODelay(wide?10000:front?20000:2000);
            if(!front){if(!reset.high())return;IODelay(wide?5000:2000);}
            d[0]=9;
            if(!lines.claim())return;
            d[0]=10;
            if(!sensor.identify())return;
            d[0]=11;
            if(!sensor.setup())return;
            d[0]=12;
            MarbleReceiverSurvey::snapshot(marble_camera_power+45,[&](unsigned r){return cio.read(r);});
            if(!cameraReceiverTrial(cio,12,gcc,sensor))d[1]|=32;
            d[0]=13;
        };
        probe();
        if(!lines.restore())d[1]|=1;
        if(wide && reset.held){pins.latch(m.reset,0);IODelay(2000);}
        if(!clock.restore())d[1]|=2;
        if(!wide && reset.held){IODelay(front?2000:1000);pins.latch(m.reset,0);IODelay(1000);}
        if(!vio.transact(false) && !vio.transact(false))d[1]|=64;
        const bool digOff=dvdd.restore();if(!avdd.restore() || !digOff)d[1]|=128;
        if(!rails.release() && !rails.release())d[1]|=4;
        if(!reset.restore())d[1]|=8;
    }
    if(!bus.restore())d[1]|=16;
}
void cameraModules(volatile uint32_t *base,unsigned requestedSlot=4){
    CameraPins pins{base};
    constexpr unsigned order[]={2,1,0};
    for(auto slot:order){
        if(requestedSlot!=4 && requestedSlot!=slot)continue;
        if(marble_camera_power[33] || marble_raw_capture[32])break;
        const auto &m=MarbleModules::modes[slot];
        auto *log=marble_module_probe+slot*300;
        for(unsigned i=0;i<300;++i)log[i]=0;
        for(unsigned i=0;i<100;++i)if(i!=32)marble_raw_capture[i]=0;
        for(unsigned i=0;i<176;++i)marble_receiver_probe[i]=0;
        const unsigned rx=((m.phy+1)<<20) | (slot?0x32103u:0x2102u|(1u<<24));
        selectedDma=&moduleDma[slot];
        selectedDma->burst=requestedSlot==4?marble_burst_probe+slot*32:nullptr;
        selectedDma->prepare({m.phy,MarbleCameraStreamPlan::raw10Stride(m.width),m.height,rx,slot?0xd5u:0x2au,m.laneSize},m.lanes);
        if(slot==2)cameraModule<2,3>(pins,m,log);
        else if(slot==1)cameraModule<1,7>(pins,m,log);
        else cameraModule<6,0>(pins,m,log);
        for(unsigned i=0;i<100;++i)log[20+i]=marble_raw_capture[i];
        for(unsigned i=0;i<176;++i)log[120+i]=marble_receiver_probe[i];
        if(log[1])marble_camera_power[33]|=log[1];
        __atomic_store_n(log+299,1,__ATOMIC_RELEASE);
        if(requestedSlot==4)IOSleep(50);
    }
}
