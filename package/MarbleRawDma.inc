// SPDX-License-Identifier: BSD-2-Clause-Patent
// One-shot capture. Pin the frame and its private translation tables for the
// diagnostic boot, including on any uncertain teardown or pending bus write.
extern "C" int armcpu_spi_attach(uint32_t,bool,void (*)(void *),void *,uint32_t *,uint64_t *) __attribute__((weak_import));
extern "C" int armcpu_spi_mask(uint32_t,bool) __attribute__((weak_import));
struct RawDma {
    IOBufferMemoryDescriptor *owner;
    uint8_t *pixels;
    MarbleRawPlan plan;
    ArmSmmu4KResult tables;
    unsigned spi;
    volatile uint32_t *burst;
    unsigned pass;
    MarbleRaw::Profile profile;
    const uint8_t *laneTable;
    static unsigned attached,ownedBank;
    static uint64_t priorTTBR;
    static RawDma *active;
    static void dispatch(void *){if(active)faultHandler(active);}
    static void faultHandler(void *p){
        auto *self=static_cast<RawDma *>(p);
        armcpu_spi_mask(self->spi,true);
        __atomic_add_fetch(&marble_raw_capture[32],1,__ATOMIC_RELEASE);
    }
    static void sync(void *p,unsigned bytes) {
        uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        uintptr_t step=4ul<<((ctr>>16)&15);
        for(uintptr_t a=(uintptr_t)p;a<(uintptr_t)p+bytes;a+=step)
            __asm__ volatile("dc civac, %0"::"r"(a):"memory");
        __asm__ volatile("dsb sy":::"memory");
    }
    void prepare(MarbleRaw::Profile mode={},const uint8_t *lanes=macroPhy){
        if(owner){
            // Reuse a single private translation per lens. A failed cleanup
            // quarantines the entire camera service before the next request.
            if(mode.phy!=profile.phy || mode.rows!=profile.rows || mode.stride!=profile.stride ||
               laneTable!=lanes || mode.rx!=profile.rx || mode.mask!=profile.mask || mode.laneBytes!=profile.laneBytes)return;
            auto *d=marble_raw_capture;
            memset(pixels,0xa5,profile.allocation());sync(pixels,profile.allocation());
            d[0]=MarbleRaw::magic;d[39]=profile.frame();d[1]=3;pass=0;
            return;
        }
        profile=mode;laneTable=lanes;
        pass=0;
        const unsigned arena=mode.allocation(),bytes=mode.frame();
        using namespace MarbleRaw;
        auto *d=marble_raw_capture;
        d[0]=magic;d[1]=1;
        const unsigned total=arena+16384;
        auto *m=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            (IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryPhysicallyContiguous,
            total,((1ull<<36)-1)&~16383ull);
        if(!m)return;
        if(m->prepare()!=kIOReturnSuccess){m->release();return;}
        IOByteCount length=0;
        const uint64_t pa=m->getPhysicalSegment(0,&length,kIOMemoryMapperNone);
        pixels=static_cast<uint8_t *>(m->getBytesNoCopy());
        d[1]=2;
        if(!pixels || length<total || !marble_raw_geometry(&plan,iova,pa,arena,pa+arena,mode.stride,mode.rows) ||
           ArmSmmu4KBuild(&plan.config,&plan.range,1,reinterpret_cast<uint64_t *>(pixels+arena),4,&tables) ||
           tables.table_pages!=2+(bytes+2097151)/2097152 || tables.leaf_pages!=(bytes+4095)/4096) {
            m->complete();m->release();return;
        }
        memset(pixels,0xa5,arena);sync(pixels,total);
        owner=m;d[37]=uint32_t(pa);d[38]=uint32_t(pa>>32);d[39]=bytes;d[1]=3;
    }
    struct IO {
        CameraWindow &lite,&lane,&smmu;
        unsigned cb;
        uint32_t rd(unsigned o){return CameraWindow::read(&lite,o);}
        void wr(unsigned o,unsigned v){CameraWindow::write(&lite,o,v);}
        uint32_t phy(unsigned o){return CameraWindow::read(&lane,o);}
        void phy(unsigned o,unsigned v){CameraWindow::write(&lane,o,v);}
        bool fault(){return (CameraWindow::read(&smmu,cb+0x58)&0xc00001feu) ||
            __atomic_load_n(&marble_raw_capture[32],__ATOMIC_ACQUIRE);}
        void wait(unsigned us){IODelay(us);}
    };
    template<class Sensor> bool capture(Sensor &sensor) {
        auto *d=marble_raw_capture;
        if(!owner || d[1]!=3 || !armcpu_spi_attach || !armcpu_spi_mask)return true;
        CameraWindow lite,lane,smmu;
        if(!lite.open(MarbleCameraHardware::kCsidLite0,0x2800) ||
           !lane.open(MarbleCameraHardware::kCsiphy[profile.phy],0x2000) ||
           !smmu.open(MARBLE_APPS_SMMU_BASE,MARBLE_APPS_SMMU_SIZE))return true;
        IO io{lite,lane,smmu,0};
        d[1]=4;
        if(!MarbleRaw::idle(io,d))return true;
        marble_apps_smmu_io bus{&smmu,CameraWindow::read,CameraWindow::write};
        marble_apps_smmu_domain dom={},check={};
        auto pick=[&](marble_apps_smmu_domain &v){
            using namespace MarbleCameraStreamPlan;
            return marble_apps_smmu_pick_owned(&bus,ownedBank,priorTTBR,kIfeSid,kIfeMask,kSids,&v);
        };
        d[2]=uint32_t(pick(dom));
        if(d[2]){
            d[4]=ownedBank;d[5]=dom.exhausted;d[6]=dom.unused_banks;d[7]=dom.free_slots;
            return true;
        }
        d[4]=dom.bank;d[5]=dom.asid;d[6]=dom.slots[0];
        if(dom.bank>=22){d[2]=140;return true;}
        io.cb=(dom.pages+dom.bank)*4096;
        const unsigned smr=0x800+4*dom.slots[0],s2=smr+0x400;
        auto read=[&](unsigned o){return CameraWindow::read(&smmu,o);};
        d[97]=read(smr);d[98]=read(s2);
        if(d[97] || (d[98]!=0x20000 && d[98]!=0)){d[2]=141;return true;}
        const auto oldS2=read(s2);
        spi=129+dom.bank;
        if(attached && attached!=spi){d[2]=143;return true;}
        active=this;
        if(!attached){
            d[2]=uint32_t(armcpu_spi_attach(spi,false,dispatch,nullptr,nullptr,nullptr));
            if(!d[2])attached=spi;
        }else d[2]=uint32_t(armcpu_spi_mask(spi,false));
        if(d[2])return true;
        if(pick(check) || check.bank!=dom.bank || check.asid!=dom.asid || check.slots[0]!=dom.slots[0]){
            d[2]=142;armcpu_spi_mask(spi,true);return true;
        }
        ArmSmmu4KIo hw={&smmu,MARBLE_APPS_SMMU_SIZE,
            [](void *p,size_t o,uint32_t *v){if((o&3)||o>MARBLE_APPS_SMMU_SIZE-4)return 1;
                *v=CameraWindow::read(p,uint32_t(o));return 0;},
            [](void *p,size_t o,uint64_t *v){if((o&7)||o>MARBLE_APPS_SMMU_SIZE-8)return 1;
                *v=*reinterpret_cast<volatile uint64_t *>(static_cast<CameraWindow *>(p)->va+o/4);return 0;},
            [](void *p,size_t o,uint32_t v){if((o&3)||o>MARBLE_APPS_SMMU_SIZE-4)return 1;
                CameraWindow::write(p,uint32_t(o),v);return 0;},
            [](void *p,size_t o,uint64_t v){if((o&7)||o>MARBLE_APPS_SMMU_SIZE-8)return 1;
                *reinterpret_cast<volatile uint64_t *>(static_cast<CameraWindow *>(p)->va+o/4)=v;
                __asm__ volatile("dsb sy":::"memory");return 0;},
            [](void *){__asm__ volatile("dsb sy":::"memory");return 0;}};
        ArmSmmu4KContextConfig ctx={};
        ctx.lower=&plan.config;ctx.lower_tables=&tables;ctx.id0=dom.id0;ctx.id2=dom.id2;ctx.asid=dom.asid;
        ArmSmmu4KProgramResult r={};
        d[1]=5;
        d[2]=ArmSmmu4KProgramDisabledContext(&hw,dom.bank,&ctx,100000,&r);
        d[7]=r.phase;
        if(d[2]){armcpu_spi_mask(spi,true);return !r.writes || r.disabled_verified;}
        MarbleIfeSurvey::observe(d+56,read);
        if(d[56]==MarbleIfeSurvey::complete && !d[63] && !read(smr) && read(s2)==oldS2 &&
           !(d[2]=ArmSmmu4KObserveOwnedContext(&hw,dom.bank,&ctx,&r))){
            d[2]=uint32_t(marble_apps_smmu_route(&bus,&dom));
            if(!d[2]){
                d[33]=read(smr);
                MarbleRaw::run(io,sensor,laneTable,d,profile);
                if(burst && !pass){
                    for(unsigned i=0;i<11;++i)burst[12+i]=io.phy(0x10b0+i*4);
                    for(unsigned i=0;i<3;++i)burst[23+i]=io.phy(0x278+i*0x400);
                }
                d[28]=read(io.cb+0x58);d[29]=read(io.cb+0x60);d[30]=read(io.cb+0x68);
                if(read(smr)==0x84600800 && read(s2)==dom.bank){
                    marble_apps_smmu_unroute(&bus,&dom);
                }else d[3]|=8;
            }
            if(read(smr) || read(s2)!=0x20000)d[3]|=8;
            else if(!oldS2)CameraWindow::write(&smmu,s2,0);
        }
        if(!(d[3]&8)){
            d[31]=ArmSmmu4KDisableOwnedContext(&hw,dom.bank,&ctx,100000,&r);
            if(d[31] || !r.disabled_verified || !r.tlb_synchronized)d[3]|=16;
            else if(!read(smr) && read(s2)==oldS2 && !read(io.cb) &&
                    read(0x1000+4*dom.bank)==0x1f300 && read(0x1800+4*dom.bank)==1){
                // CBAR can only hold a supported translation type. Preserve
                // the disabled attributes and retain the full TTBR identity.
                const uint64_t root=uint64_t(read(io.cb+0x20))|(uint64_t(read(io.cb+0x24))<<32);
                if(root!=r.readback.ttbr0 || !root)d[3]|=32;
                else {ownedBank=dom.bank;priorTTBR=root;}
            }else d[3]|=32;
        }
        armcpu_spi_mask(spi,true);
        // A sensor standby timeout is distinct from DMA quiescence. Keep
        // diagnostics available after verified WM stop and TLB teardown.
        if(!(d[3]&~1u) && d[33]){
            sync(pixels,profile.allocation());
            if(MarbleRaw::pixels(pixels,d,profile) && (d[1]>=12 && d[1]<=14) && !(d[28]&0xc00001feu) && !d[32] && !(d[24]&0x10080000))
                __atomic_store_n(&marble_raw_capture[34],1,__ATOMIC_RELEASE);
        }
        return !d[3];
    }
    // Re-arm only after WM stop, sensor standby, unroute, TLB completion
    // and a complete first frame. Keep the rail and MCLK lease across shots.
    template<class Sensor> bool pair(Sensor &sensor){
        auto *d=marble_raw_capture;
        for(pass=0;pass<2;++pass){
            bool clean=capture(sensor);
            if(!burst)return clean;
            auto *out=burst+6*pass;
            out[0]=d[1];out[1]=d[2];out[2]=d[3];out[3]=d[34];out[4]=d[35];
            if(!clean || d[2] || !d[34] || d[32] || !ownedBank || !priorTTBR)return clean;
            uint32_t hash=2166136261u;
            for(unsigned n=0;n<profile.frame();n+=47)hash=(hash^pixels[n])*16777619u;
            out[5]=hash;
            if(pass==1)break;
            memset(pixels,0xa5,profile.allocation());sync(pixels,profile.allocation());
            for(unsigned i=1;i<100;++i)if((i<37 || i>39) && i!=32)d[i]=0;
            d[1]=3;
        }
        return true;
    }
};
unsigned RawDma::attached,RawDma::ownedBank;
uint64_t RawDma::priorTTBR;
RawDma *RawDma::active;
static RawDma rawDma={};
static RawDma *selectedDma=&rawDma;
