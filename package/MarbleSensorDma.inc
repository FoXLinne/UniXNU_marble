// SPDX-License-Identifier: BSD-2-Clause-Patent
// SLPI-only adaptation of audio/MarbleVoiceDma.inc for marble_live.dts.
// This translation unit runs exclusively in the pre-mount sensor loop.
struct RpcWindow {
    Window w;
    IOMemoryMap *map;
    volatile uint8_t *va;
    bool open(uint64_t base,uint64_t bytes) {
        if (!mapWindow(w,base,bytes)) return false;
        map=w.map;va=w.va;return true;
    }
    uint32_t read(unsigned off) {return rd(w,off);}
    void write(unsigned off,uint32_t val) {wr(w,off,val);}
};
static volatile int32_t dmaStats[9];
static RpcWindow srMm;
static marble_apps_smmu_domain srDomain;
static IOBufferMemoryDescriptor *srOwner;
static uint8_t *srMapping;
static ArmSmmu4KConfig srConfig;
static ArmSmmu4KResult srTables;
static ArmSmmu4KContextConfig srCtx;
static uint64_t srSession;
static constexpr unsigned srRpcArena=kControlPage;
static const marble_apps_smmu_io srLease={
    nullptr,
    [](void *,uint32_t o)->uint32_t{return srMm.read(o);},
    [](void *,uint32_t o,uint32_t v){srMm.write(o,v);}
};
static const ArmSmmu4KIo srBus={
    nullptr,MARBLE_APPS_SMMU_SIZE,
    [](void *,size_t o,uint32_t *v){
        if ((o&3) || o>MARBLE_APPS_SMMU_SIZE-4) return 1;
        *v=srMm.read(unsigned(o));return 0;
    },
    [](void *,size_t o,uint64_t *v){
        if ((o&7) || o>MARBLE_APPS_SMMU_SIZE-8) return 1;
        *v=*reinterpret_cast<volatile uint64_t *>(srMm.map->getVirtualAddress()+o);return 0;
    },
    [](void *,size_t o,uint32_t v){
        if ((o&3) || o>MARBLE_APPS_SMMU_SIZE-4) return 1;
        srMm.write(unsigned(o),v);return 0;
    },
    [](void *,size_t o,uint64_t v){
        if ((o&7) || o>MARBLE_APPS_SMMU_SIZE-8) return 1;
        *reinterpret_cast<volatile uint64_t *>(srMm.map->getVirtualAddress()+o)=v;
        __asm__ volatile("dsb sy" ::: "memory");return 0;
    },
    [](void *){__asm__ volatile("dsb sy" ::: "memory");return 0;}
};
static void srFault(void *) {
    armcpu_spi_mask(32+97+srDomain.bank,true);
    dmaStats[7]=int(srMm.read((srDomain.pages+srDomain.bank)*4096+0x58));
    __atomic_fetch_add(&dmaStats[6],1,__ATOMIC_RELEASE);
}
static bool srOwnRoute() {
    if (!srDomain.routed || !srMm.va || srDomain.count!=1) return false;
    const unsigned slot=4*srDomain.slots[0];
    return srMm.read(0x800+slot)==(0x80000000u|srDomain.sids[0]) &&
           srMm.read(0xc00+slot)==srDomain.bank;
}
static bool srRpcMemoryReady() {
    ArmSmmu4KProgramResult result={};
    return srMapping && srSession && srOwnRoute() &&
           !__atomic_load_n(&dmaStats[6],__ATOMIC_ACQUIRE) &&
           !ArmSmmu4KObserveOwnedContext(&srBus,srDomain.bank,&srCtx,&result);
}
static void srRpcStop() {
    // Leave all allocations wired until reset, including on incomplete RPCs.
    if (!srOwnRoute()) return;
    srMm.write(0xc00+4*srDomain.slots[0],2u<<16);
    if (srMm.read(0xc00+4*srDomain.slots[0])!=(2u<<16)) return;
    srDomain.routed=false;
    ArmSmmu4KProgramResult result={};
    ArmSmmu4KDisableOwnedContext(&srBus,srDomain.bank,&srCtx,100000,&result);
}
static int srRpcPrepare() {
    using namespace MarbleSensorRpc;
    auto *s=dmaStats;
    if (srOwner || srMm.va || !armcpu_spi_attach || !armcpu_spi_mask) return -EINVAL;
    s[0]=1;
    if (!srMm.open(MARBLE_APPS_SMMU_BASE,MARBLE_APPS_SMMU_SIZE)) return -EIO;
    uint16_t sid=0;
    int rc=-EBUSY;
    for (unsigned session=1;session<=2;++session) {
        sid=uint16_t(0x540+session);
        rc=marble_apps_smmu_pick(&srLease,&sid,nullptr,1,&srDomain);
        if (!rc) {srSession=session;break;}
        if (rc!=-EBUSY) return rc;
    }
    if (rc) return rc;
    s[2]=int(srSession);s[3]=int(srDomain.bank);s[4]=int(srDomain.asid);
    if (srDomain.bank>=22 || ((srDomain.id2>>4)&15)!=1) return -ENOTSUP;
    s[0]=2;
    constexpr unsigned pages=4, total=srRpcArena+pages*4096;
    constexpr uint64_t limit=1ull<<36;
    srOwner=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        total,(limit-1)&~uint64_t(16383));
    if (!srOwner || srOwner->prepare()!=kIOReturnSuccess) return -ENOMEM;
    IOByteCount length=0;
    const uint64_t pa=srOwner->getPhysicalSegment(0,&length,kIOMemoryMapperNone);
    auto *base=static_cast<uint8_t *>(srOwner->getBytesNoCopy());
    if (!base || !pa || (pa&16383) || length<total || pa>limit-total) return -EINVAL;
    bzero(base,total);
    // One 4 KiB control leaf, followed by 15 private listener leaves.
    // Neither page tables nor the vendor archive are mapped to the DSP.
    ArmSmmu4KRange range={kIova,pa,kControlPage,ArmSmmu4KRead|ArmSmmu4KWrite,0,3};
    srConfig={32,36,pa+srRpcArena,kControlPage/Page};
    rc=ArmSmmu4KBuild(&srConfig,&range,1,reinterpret_cast<uint64_t *>(base+srRpcArena),pages,&srTables);
    if (rc || srTables.leaf_pages!=kControlPage/Page) return rc?rc:-EINVAL;
    srCtx.lower=&srConfig;srCtx.lower_tables=&srTables;
    srCtx.id0=srDomain.id0;srCtx.id2=srDomain.id2;srCtx.asid=srDomain.asid;
    ArmSmmu4KContextImage image={};
    if ((rc=ArmSmmu4KEncodeContext(&srCtx,&image))) return rc;
    for (unsigned i=0;i<total;i+=64)
        __asm__ volatile("dc civac, %0" :: "r"(base+i) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    // Use only the descriptor's original mapping. Never alias the same PA
    // with a second cache mode. DMA ownership transfers use explicit PoC ops.
    srMapping=base;
    s[0]=3;
    if ((rc=armcpu_spi_attach(32+97+srDomain.bank,false,srFault,nullptr,nullptr,nullptr))) return rc;
    marble_apps_smmu_domain check={};
    if (marble_apps_smmu_pick(&srLease,&sid,nullptr,1,&check) || check.bank!=srDomain.bank ||
        check.asid!=srDomain.asid || check.slots[0]!=srDomain.slots[0]) return -EBUSY;
    ArmSmmu4KProgramResult result={};
    s[0]=4;
    rc=ArmSmmu4KProgramDisabledContext(&srBus,srDomain.bank,&srCtx,100000,&result);
    s[5]=int(result.phase);
    if (rc) return rc;
    s[0]=5;
    if ((srMm.read(0x800+4*srDomain.slots[0])&0x80000000u) ||
        ArmSmmu4KObserveOwnedContext(&srBus,srDomain.bank,&srCtx,&result)) return -EBUSY;
    if ((srDomain.id0&(1u<<30)) && !(srDomain.id0&(1u<<26))) {
        const unsigned cb=(srDomain.pages+srDomain.bank)*4096;
        if (srBus.write64(nullptr,cb+0x800,kIova)) return -EIO;
        unsigned i=0;
        while ((srMm.read(cb+0x8f0)&1) && i++<1000) marbleMicrosecondDelay(1);
        uint64_t translated=0;
        if ((srMm.read(cb+0x8f0)&1) || srBus.read64(nullptr,cb+0x50,&translated) ||
            (translated&1) || (translated&0x0000fffffffff000ULL)!=pa) return -EIO;
        s[8]=1;
    }
    s[0]=6;
    if ((rc=marble_apps_smmu_route(&srLease,&srDomain))) return rc;
    if (!srRpcMemoryReady()) {srRpcStop();return -EIO;}
    s[0]=7;
    return 0;
}
