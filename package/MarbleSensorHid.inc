// SPDX-License-Identifier: BSD-2-Clause-Patent
// The HID metaclasses share NativeHomeInput's existing late registration.
// Neither the USB diagnostic path nor a DSP callback calls handleReport.
#include "MarbleSensorHid.h"
#include "MarbleMotionPolicy.h"
extern "C" {
extern volatile uint32_t marble_backlight_stats[8];
extern volatile int32_t native_xigua_handset[36];
volatile uint32_t marble_motion_stats[24];
void marble_motion_publish(const uint32_t *,bool);
#if MARBLE_ALS_BRIDGE
uint64_t marble_light_snapshot(void);
bool marble_als_snapshot(uint32_t out[8]);
bool marble_light_publish(uint32_t,uint32_t,uint32_t);
bool marble_als_publish(uint32_t,uint32_t,const uint32_t crgb[8]);
bool native_marble_sample_als_patch(uint8_t rgbOut[3]) __attribute__((weak));
#endif
void native_touch_publish(unsigned,const uint8_t *);
}
static uint32_t motionPending;
extern "C" void marble_motion_notify(void) {
    if (!__atomic_exchange_n(&motionPending,1,__ATOMIC_ACQ_REL))
        thread_wakeup((event_t)&motionPending);
}
static void motionWait(unsigned ms) {
    if (__atomic_exchange_n(&motionPending,0,__ATOMIC_ACQ_REL)) return;
    assert_wait_timeout((event_t)&motionPending, THREAD_UNINT, ms, kMillisecondScale);
    if (__atomic_exchange_n(&motionPending,0,__ATOMIC_ACQ_REL))
        clear_wait(current_thread(),THREAD_AWAKENED);
    else thread_block(THREAD_CONTINUE_NULL);
}
static void motionUpdate(const uint32_t *s) {
    static MarbleMotion::Policy policy;
    static MarbleMotion::Proximity prox;
    static uint32_t lastAccel, lastLight, lastProx, lastTime, prev[7];
    static int32_t light=-1;
    static bool near=false,haveProx=false;
    uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    const uint32_t now=uint32_t(ns/1000000);
    auto *m=marble_motion_stats;
    ++m[0];
    const bool on=marble_backlight_stats[7]!=0;
    const bool receiver=native_xigua_handset[2]==6 && native_xigua_handset[19]==1;
    if (s && s[16]==1) {
        int32_t val[3]={};uint64_t tick=0;
        if (lastProx!=s[101] && MarbleSensorHid::decode(3,s,0,tick,val)) {
            lastProx=s[101];near=val[0]!=0;haveProx=true;++m[1];
        }
        if (lastLight!=s[94] && MarbleSensorHid::decode(2,s,0,tick,val)) {
            lastLight=s[94];light=val[0];++m[2];
        }
        if (lastAccel!=s[80] && MarbleSensorHid::decode(0,s,0,tick,val)) {
            if (lastTime && now-lastTime>500) policy=MarbleMotion::Policy{};
            lastTime=now;lastAccel=s[80];++m[3];
            // Missing proximity reports must not disable lift-to-wake. The
            // receiver/near state is a positive block only when available.
            if (policy.input(now,-val[0],-val[1],-val[2],on,receiver || near)) {
                ++m[4];m[5]=now;
            }
        }
    } else {near=false;haveProx=false;light=-1;policy=MarbleMotion::Policy{};}
    const bool blank=prox.update(now,receiver && haveProx && now-lastTime<750,near);
#if MARBLE_ALS_BRIDGE
    // Piggyback on the existing worker. Do not wake it for the auxiliary
    // stream or use a raw signal to drive a standard HID light sensor.
    static uint32_t lastSeq, lastPublish;
    const uint64_t sample=marble_light_snapshot();
    const uint32_t seq=uint32_t(sample>>32);
    if (!on || receiver || blank || light!=0 || !s || !seq) {
        lastSeq=seq;
        lastPublish=0;
    } else if (seq!=lastSeq && (!lastPublish || now-lastPublish>=200)) {
        uint32_t crgb[8]={};
        const bool haveCrgb=marble_als_snapshot(crgb) && crgb[0]==seq;
        if (marble_light_publish(seq,now,uint32_t(sample))) {
            if (haveCrgb) marble_als_publish(seq,now,crgb);
            lastPublish=now;lastSeq=seq;
            m[18]=seq;m[19]=uint32_t(sample);m[20]=now;++m[21];
        }
    }
#endif
    uint32_t v[]={0x4d533236,policy.orientation,uint32_t(light),unsigned(near),unsigned(on),
        m[4],m[5],unsigned(receiver),unsigned(blank)};
    for(unsigned j=0;j<9;++j)m[6+j]=v[j];
    if (blank!=bool(m[15])) {m[15]=blank;++m[16];}
    // Publish semantic edges only. No raw motion values cross this interface.
    if (prev[0]!=v[1] || prev[1]!=v[2] || prev[2]!=v[3] || prev[3]!=v[4] ||
        prev[4]!=v[5] || prev[5]!=v[7] || prev[6]!=v[8] || !m[17]) {
        prev[0]=v[1];prev[1]=v[2];prev[2]=v[3];prev[3]=v[4];prev[4]=v[5];prev[5]=v[7];prev[6]=v[8];
        ++m[17];marble_motion_publish(v,blank);
    }
}
#include <kern/thread.h>
extern "C" int marble_ssc_diagnostics(uint32_t *);
extern "C" int marble_ssc_capture_active(void);
extern "C" void marble_slpi_rpc_step(unsigned *);
extern "C" void marble_slpi_rpc_detail(unsigned *);
extern "C" volatile int32_t native_slpi_stats[16];
namespace {
struct SensorHealth {
    unsigned word[32];
    void put(unsigned i,unsigned v) {__atomic_store_n(word+i,v,__ATOMIC_RELEASE);}
};
static SensorHealth *motionHealth;
}
extern "C" void marble_sensor_hid_stats(unsigned *out) {
    auto *p=__atomic_load_n(&motionHealth,__ATOMIC_ACQUIRE);
    if (p) for (unsigned j=0;j<32;++j) out[j]=__atomic_load_n(p->word+j,__ATOMIC_ACQUIRE);
}
#if MARBLE_ALS_BRIDGE
// Pure-integer kernel OLED leakage subtraction (normal PWM table from
// lightSensorConfig.json) so Marble Ambient Light HID reports real ambient lux
// without floating-point instructions in kernel space.
static uint32_t marbleIsqrt64(uint64_t n) {
    uint64_t x=n,y=(x+1)>>1;
    while (y<x) {x=y;y=(x+n/x)>>1;}
    return uint32_t(x);
}
static uint32_t marbleInterpLeakMilli(const uint32_t tbl[24],uint32_t code) {
    static constexpr uint32_t kCode[24]={
        0,10,50,100,150,200,250,300,350,400,450,500,550,600,650,800,950,1100,1250,1400,1550,1700,1850,2047};
    if (code==0) return 0;
    for (unsigned i=1;i<24u;++i) {
        if (code<=kCode[i]) {
            const uint64_t span=kCode[i]-kCode[i-1];
            const uint64_t dy=tbl[i]-tbl[i-1];
            return tbl[i-1]+uint32_t((dy*(code-kCode[i-1])+span/2)/span);
        }
    }
    return tbl[23];
}
static int32_t marbleEstimateKernelLuxMilli(uint32_t cMilli,uint32_t panelLevel4095,
                                            bool haveRgb,const uint8_t rgb[3]) {
    static constexpr uint32_t kLeakW[24]={
        0,80003,245008,455015,655022,865029,1060036,1265043,1450049,1575053,1745059,1885064,
        2065070,2260077,2455083,3140107,3570121,3970135,4415150,4895166,5470186,6065206,6710228,7605258};
    static constexpr uint32_t kLeakR[24]={
        0,40001,105004,185006,265009,345012,425014,510017,590020,645022,700024,765026,
        830028,900031,980033,1235042,1395047,1560053,1725059,1900064,2100071,2305078,2540086,2855097};
    static constexpr uint32_t kLeakG[24]={
        0,30001,110004,220007,315011,420014,515017,620021,700024,770026,850029,935032,
        1025035,1125038,1230042,1590054,1825062,2030069,2270077,2525086,2800095,3115106,3415116,3895132};
    static constexpr uint32_t kLeakB[24]={
        0,10000,35001,55002,80003,105004,130004,155005,180006,200007,220007,240008,
        265009,290010,320011,410014,470016,520018,585020,655022,730025,810028,900031,1030035};
    uint64_t leakMilli=0;
    if (panelLevel4095>4u) {
        if (haveRgb && rgb) {
            const uint32_t code=panelLevel4095>=2047u?2047u:panelLevel4095;
            const uint64_t lr=marbleInterpLeakMilli(kLeakR,code);
            const uint64_t lg=marbleInterpLeakMilli(kLeakG,code);
            const uint64_t lb=marbleInterpLeakMilli(kLeakB,code);
            const uint64_t wr=uint64_t(rgb[0])*rgb[0];
            const uint64_t wg=uint64_t(rgb[1])*rgb[1];
            const uint64_t wb=uint64_t(rgb[2])*rgb[2];
            leakMilli=(lr*wr+lg*wg+lb*wb+32512ULL)/65025ULL;
        } else {
            const uint64_t norm=panelLevel4095>=2047u?2047u:panelLevel4095;
            const uint64_t sq=marbleIsqrt64((norm<<13)/2047ULL*2048ULL);
            uint32_t code=uint32_t((norm*sq+2048ULL)>>12);
            if (code>2047u) code=2047u;
            leakMilli=marbleInterpLeakMilli(kLeakW,code)>>2;
        }
        if (panelLevel4095>2047u)
            leakMilli=(leakMilli*panelLevel4095+1023ULL)/2047ULL;
    }
    if (uint64_t(cMilli)<=leakMilli) return 0;
    const uint64_t luxMilli=(uint64_t(cMilli)-leakMilli+9ULL)/19ULL;
    return luxMilli>uint64_t(INT32_MAX)?INT32_MAX:int32_t(luxMilli);
}
#endif
class MarbleSensorInput : public IOHIDDevice {
    OSDeclareDefaultStructors(MarbleSensorInput)
    IOWorkLoop *loop=nullptr;
    IOBufferMemoryDescriptor *buffer=nullptr;
    unsigned index=0;
    uint64_t last=0;
    uint32_t lastAlsSeq=0;
    int32_t alsHist[3]={};
    int32_t alsSmooth=-1;
    uint8_t alsHistCount=0,alsHistIdx=0;
    bool matched=false;
    uint32_t sent=0;
public:
    void selectSensor(unsigned i) {index=i;}
    IOWorkLoop *getWorkLoop() const override {return loop;}
    OSString *newTransportString() const override {return OSString::withCString("SSC");}
    OSString *newProductString() const override {return OSString::withCString(MarbleSensorHid::specs[index].name);}
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        const auto &s=MarbleSensorHid::specs[index];
        *out=IOBufferMemoryDescriptor::withBytes(s.desc,s.len,kIODirectionNone);
        return *out?kIOReturnSuccess:kIOReturnNoMemory;
    }
    bool start(IOService *parent) override {
        const auto &s=MarbleSensorHid::specs[index];
        loop=IOWorkLoop::workLoop();
        uint8_t zero[6]={};
        buffer=IOBufferMemoryDescriptor::withBytes(zero,s.bytes,kIODirectionNone);
        if (!buffer || !loop) return false;
        setProperty("Built-In",true);setProperty("HIDDefaultBehavior",true);
        setProperty("LocationID",0x53430000u+index,32);
        setProperty("ReportInterval",index<2?20000ULL:200000ULL,32);
        if (index==3) {setProperty("Placement",1ULL,32);setProperty("NeedsHostState",false);}
        return IOHIDDevice::start(parent);
    }
    void stop(IOService *provider) override { IOHIDDevice::stop(provider); }
    void free() override {OSSafeReleaseNULL(buffer);OSSafeReleaseNULL(loop);IOHIDDevice::free();}
    void pump(const uint32_t *snapshot,SensorHealth &h,bool scan) {
        using namespace MarbleSensorHid;
        if (!matched && scan) {
            auto *driver=findEventDriver(this,4);
            if (driver) {
                driver->setProperty("Built-In",kOSBooleanTrue);
                if (index==3) {driver->setProperty("Placement",1ULL,32);driver->setProperty("NeedsHostState",false);}
                matched=true;
                h.put(4+index,1u|(driver->getProperty("SupportsAccelEvents")?2u:0u)|
                    (driver->getProperty("SupportsGyroEvents")?4u:0u));
            }
        }
        if (!matched && index!=2) return;
        const bool screenOn=__atomic_load_n(&marble_backlight_stats[7],__ATOMIC_ACQUIRE)!=0;
        int32_t xyz[3]={};uint64_t stamp=0;
        bool haveSample=false;
#if MARBLE_ALS_BRIDGE
        if (index==2) {
            if (!screenOn) {
                alsHistCount=0;alsHistIdx=0;alsSmooth=-1;
            } else {
                uint32_t crgb[8]={};
                if (marble_als_snapshot(crgb) && crgb[0] && crgb[0]!=lastAlsSeq) {
                    uint8_t rgb[3]={};
                    const bool haveRgb=&native_marble_sample_als_patch && native_marble_sample_als_patch(rgb);
                    int32_t raw=marbleEstimateKernelLuxMilli(crgb[2],marble_backlight_stats[2],haveRgb,rgb);
                    alsHist[alsHistIdx]=raw;
                    alsHistIdx=(alsHistIdx+1)%3;
                    if (alsHistCount<3) ++alsHistCount;
                    int32_t med=raw;
                    if (alsHistCount==3) {
                        int32_t a=alsHist[0],b=alsHist[1],c=alsHist[2];
                        if (a>b) {int32_t t=a;a=b;b=t;}
                        if (b>c) {int32_t t=b;b=c;c=t;}
                        if (a>b) {int32_t t=a;a=b;b=t;}
                        med=b;
                    }
                    alsSmooth=(alsSmooth<0)?med:int32_t((int64_t(alsSmooth)*3+med+2)/4);
                    xyz[0]=alsSmooth;
                    stamp=mach_absolute_time();
                    lastAlsSeq=crgb[0];
                    haveSample=true;
                }
            }
        }
#endif
        if (!haveSample && !decode(index,snapshot,last,stamp,xyz)) return;
        // Gate Accel/Gyro/ALS HID delivery during screen-off so backboardd is not
        // woken 100+ times/sec while locked; kernel motionUpdate still handles raise-to-wake.
        if (!screenOn && index!=3) {
            if (!haveSample) last=stamp;
            return;
        }
        uint8_t data[6]={};encode(index,xyz,data);
        unsigned n=specs[index].bytes;
        if (buffer->writeBytes(0,data,n)!=n) return;
        // Absolute time comes from the AP, independent of the DSP epoch.
        IOReturn result=handleReportWithTime(mach_absolute_time(),buffer,kInputReportType,0);
        h.put(12+index,uint32_t(result));
        if (!result) {if (!haveSample) last=stamp;h.put(8+index,++sent);}
        if (index>=2 && !result) {
            setProperty("MarbleReading",uint64_t(uint32_t(xyz[0])),32);
            setProperty("MarbleSampleTicks",stamp,64);
        }
    }
};
OSDefineMetaClassAndStructors(MarbleSensorInput,IOHIDDevice)
static void marbleSensorWorker(void *arg,wait_result_t) {
    auto *parent=static_cast<IOService *>(arg);
    auto *h=motionHealth;
    thread_set_thread_name(current_thread(),"marble-sensors");
    MarbleSensorInput *dev[4]={};
    unsigned created=0,attempted=0,iteration=0;
    h->put(0,2);
    for (;;) {
        unsigned rpc[2]={};
        marble_slpi_rpc_step(rpc);
        h->put(2,rpc[0]);h->put(3,rpc[1]);
        if (rpc[0]>>31 || native_slpi_stats[0]<0) {h->put(0,0xffff0001);break;}
        const bool scan=!(iteration++%25);
        if (scan) {
            unsigned detail[8]={};marble_slpi_rpc_detail(detail);
            for (unsigned i=0;i<8;i++) h->put(16+i,detail[i]);
        }
        uint32_t s[115]={};
        const bool valid=native_slpi_stats[0]==13 && marble_ssc_diagnostics(s);
        if (valid || native_slpi_stats[0]!=13) motionUpdate(valid?s:nullptr);
        if (valid) {
            for (unsigned i=0;i<4;++i) {
                const unsigned bit=1u<<i;
                if (!(attempted&bit) && (s[28]&s[108]&bit) && s[80+7*i+3]) {
                    attempted|=bit;
                    auto *d=new MarbleSensorInput;
                    if (!d) continue;
                    d->selectSensor(i);
                    if (!d->init() || !d->attach(parent)) {d->release();continue;}
                    if (!d->start(parent)) {d->detach(parent);d->release();continue;}
                    dev[i]=d;created|=bit;h->put(1,created);
                }
                if (dev[i]) dev[i]->pump(s,*h,scan);
            }
            if (scan) {
                h->put(24,s[108]);h->put(25,s[109]);
                for(unsigned j=0;j<5;j++) h->put(26+j,s[110+j]);
                h->put(31,attempted);
            }
        }
        if (created==15) {
            const bool screenOn=__atomic_load_n(&marble_backlight_stats[7],__ATOMIC_ACQUIRE)!=0;
            motionWait(screenOn?200:1000);
        } else IOSleep((rpc[0]&32)?4:25);
    }
    motionUpdate(nullptr);
    parent->release();
    thread_terminate(current_thread());
}
extern "C" void marble_sensor_hid_start(IOService *parent) {
    if (!marble_ssc_capture_active() || !parent || motionHealth) return;
    auto *h=static_cast<SensorHealth *>(IOMallocZero(sizeof(SensorHealth)));
    if (!h) return;
    h->put(0,1);
    __atomic_store_n(&motionHealth,h,__ATOMIC_RELEASE);
    parent->retain();
    thread_t worker=nullptr;
    if (kernel_thread_start(marbleSensorWorker,parent,&worker)!=KERN_SUCCESS) {
        h->put(0,0xffff0002);parent->release();return;
    }
    thread_deallocate(worker);
}
