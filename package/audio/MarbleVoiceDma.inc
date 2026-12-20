// SPDX-License-Identifier: BSD-2-Clause-Patent
// Independent ADSP FastRPC compute context. The board DTS assigns 0x1803,
// 0x1804 and 0x1805 to three distinct sessions, not stream aliases.
static Window vgMm;
static marble_apps_smmu_domain vgDomain;
static IOBufferMemoryDescriptor *vgOwner;
static IOMemoryMap *vgMapping;
static ArmSmmu4KConfig vgConfig;
static ArmSmmu4KResult vgTables;
static ArmSmmu4KContextConfig vgCtx;
static uint64_t vgSession;
static constexpr unsigned vgRpcArena=16384;
static const marble_apps_smmu_io vgLease={
    nullptr,
    [](void *,uint32_t o)->uint32_t{return vgMm.read(o);},
    [](void *,uint32_t o,uint32_t v){vgMm.write(o,v);}
};
static const ArmSmmu4KIo vgBus={
    nullptr,MARBLE_APPS_SMMU_SIZE,
    [](void *,size_t o,uint32_t *v){
        if ((o&3) || o>MARBLE_APPS_SMMU_SIZE-4) return 1;
        *v=vgMm.read(unsigned(o));return 0;
    },
    [](void *,size_t o,uint64_t *v){
        if ((o&7) || o>MARBLE_APPS_SMMU_SIZE-8) return 1;
        *v=*reinterpret_cast<volatile uint64_t *>(vgMm.map->getVirtualAddress()+o);return 0;
    },
    [](void *,size_t o,uint32_t v){
        if ((o&3) || o>MARBLE_APPS_SMMU_SIZE-4) return 1;
        vgMm.write(unsigned(o),v);return 0;
    },
    [](void *,size_t o,uint64_t v){
        if ((o&7) || o>MARBLE_APPS_SMMU_SIZE-8) return 1;
        *reinterpret_cast<volatile uint64_t *>(vgMm.map->getVirtualAddress()+o)=v;
        __asm__ volatile("dsb sy" ::: "memory");return 0;
    },
    [](void *){__asm__ volatile("dsb sy" ::: "memory");return 0;}
};
static void vgFault(void *) {
    armcpu_spi_mask(32+97+vgDomain.bank,true);
    native_xigua_rpc[7]=int(vgMm.read((vgDomain.pages+vgDomain.bank)*4096+0x58));
    __atomic_fetch_add(&native_xigua_rpc[6],1,__ATOMIC_RELEASE);
}
static bool vgOwnRoute() {
    if (!vgDomain.routed || !vgMm.va || vgDomain.count!=1) return false;
    const unsigned slot=4*vgDomain.slots[0];
    return vgMm.read(0x800+slot)==(0x80000000u|vgDomain.sids[0]) &&
           vgMm.read(0xc00+slot)==vgDomain.bank;
}
static bool vgRpcMemoryReady() {
    ArmSmmu4KProgramResult result={};
    return vgMapping && vgSession && vgOwnRoute() &&
           !__atomic_load_n(&native_xigua_rpc[6],__ATOMIC_ACQUIRE) &&
           !ArmSmmu4KObserveOwnedContext(&vgBus,vgDomain.bank,&vgCtx,&result);
}
static void vgRpcStop() {
    // Leave all allocations wired until reset, including on incomplete RPCs.
    if (!vgOwnRoute()) return;
    vgMm.write(0xc00+4*vgDomain.slots[0],2u<<16);
    if (vgMm.read(0xc00+4*vgDomain.slots[0])!=(2u<<16)) return;
    vgDomain.routed=false;
    ArmSmmu4KProgramResult result={};
    ArmSmmu4KDisableOwnedContext(&vgBus,vgDomain.bank,&vgCtx,100000,&result);
}
static int vgRpcPrepare() {
    using namespace marble_rpc;
    auto *s=native_xigua_rpc;
    if (vgOwner || vgMm.va || !armcpu_spi_attach || !armcpu_spi_mask) return -EINVAL;
    s[0]=1;
    if (!vgMm.open(MARBLE_APPS_SMMU_BASE,MARBLE_APPS_SMMU_SIZE)) return -EIO;
    uint16_t sid=0;
    int rc=-EBUSY;
    for (unsigned session=3;session<=5;++session) {
        sid=uint16_t(0x1800+session);
        rc=marble_apps_smmu_pick(&vgLease,&sid,nullptr,1,&vgDomain);
        if (!rc) {vgSession=session;break;}
        if (rc!=-EBUSY) return rc;
    }
    if (rc) return rc;
    s[2]=int(vgSession);s[3]=int(vgDomain.bank);s[4]=int(vgDomain.asid);
    if (vgDomain.bank>=22 || vgDomain.bank==dmaContext/4096-vgDomain.pages ||
        vgDomain.slots[0]==dmaSlot || ((vgDomain.id2>>4)&15)!=1) return -ENOTSUP;
    s[0]=2;
    constexpr unsigned pages=4, total=vgRpcArena+pages*4096;
    constexpr uint64_t limit=1ull<<36;
    vgOwner=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        total,(limit-1)&~uint64_t(16383));
    if (!vgOwner || vgOwner->prepare()!=kIOReturnSuccess) return -ENOMEM;
    IOByteCount length=0;
    const uint64_t pa=vgOwner->getPhysicalSegment(0,&length,kIOMemoryMapperNone);
    auto *base=static_cast<uint8_t *>(vgOwner->getBytesNoCopy());
    if (!base || !pa || (pa&16383) || length<total || pa>limit-total ||
        overlap(pa,total,marble_audio_dma_physical,kAudioDmaBytes)) return -EINVAL;
    bzero(base,total);
    // A single 4 KiB leaf. The rest of the CPU page, page tables and all
    // ordinary audio memory remain inaccessible to this RPC session.
    ArmSmmu4KRange range={kIova,pa,kControlPage,ArmSmmu4KRead|ArmSmmu4KWrite,0,3};
    vgConfig={32,36,pa+vgRpcArena,kControlPage/Page};
    rc=ArmSmmu4KBuild(&vgConfig,&range,1,reinterpret_cast<uint64_t *>(base+vgRpcArena),pages,&vgTables);
    if (rc || vgTables.leaf_pages!=1) return rc?rc:-EINVAL;
    vgCtx.lower=&vgConfig;vgCtx.lower_tables=&vgTables;
    vgCtx.id0=vgDomain.id0;vgCtx.id2=vgDomain.id2;vgCtx.asid=vgDomain.asid;
    ArmSmmu4KContextImage image={};
    if ((rc=ArmSmmu4KEncodeContext(&vgCtx,&image))) return rc;
    for (unsigned i=0;i<total;i+=64)
        __asm__ volatile("dc civac, %0" :: "r"(base+i) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    vgMapping=vgOwner->createMappingInTask(kernel_task,0,kIOMapAnywhere|kIOMapWriteCombineCache,0,vgRpcArena);
    if (!vgMapping || !vgMapping->getVirtualAddress()) return -ENOMEM;
    s[0]=3;
    if ((rc=armcpu_spi_attach(32+97+vgDomain.bank,false,vgFault,nullptr,nullptr,nullptr))) return rc;
    marble_apps_smmu_domain check={};
    if (marble_apps_smmu_pick(&vgLease,&sid,nullptr,1,&check) || check.bank!=vgDomain.bank ||
        check.asid!=vgDomain.asid || check.slots[0]!=vgDomain.slots[0]) return -EBUSY;
    ArmSmmu4KProgramResult result={};
    s[0]=4;
    rc=ArmSmmu4KProgramDisabledContext(&vgBus,vgDomain.bank,&vgCtx,100000,&result);
    s[5]=int(result.phase);
    if (rc) return rc;
    s[0]=5;
    if ((vgMm.read(0x800+4*vgDomain.slots[0])&0x80000000u) ||
        ArmSmmu4KObserveOwnedContext(&vgBus,vgDomain.bank,&vgCtx,&result)) return -EBUSY;
    if ((vgDomain.id0&(1u<<30)) && !(vgDomain.id0&(1u<<26))) {
        const unsigned cb=(vgDomain.pages+vgDomain.bank)*4096;
        if (vgBus.write64(nullptr,cb+0x800,kIova)) return -EIO;
        unsigned i=0;
        while ((vgMm.read(cb+0x8f0)&1) && i++<1000) marbleMicrosecondDelay(1);
        uint64_t translated=0;
        if ((vgMm.read(cb+0x8f0)&1) || vgBus.read64(nullptr,cb+0x50,&translated) ||
            (translated&1) || (translated&0x0000fffffffff000ULL)!=pa) return -EIO;
        s[8]=1;
    }
    s[0]=6;
    if ((rc=marble_apps_smmu_route(&vgLease,&vgDomain))) return rc;
    if (!vgRpcMemoryReady()) {vgRpcStop();return -EIO;}
    s[0]=7;
    return 0;
}
