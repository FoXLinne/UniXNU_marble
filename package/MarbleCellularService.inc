// SPDX-License-Identifier: BSD-2-Clause-Patent
// Same lifetime as the board MPSS worker. The network report is diagnostic
// only.
#include <sys/sysctl.h>
#include "MarbleCellularService.h"
extern "C" {
volatile int32_t native_xigua_service[28];
volatile int32_t native_xigua_ct[8];
extern volatile uint64_t marble_system_sleep[24];
}
static IOLock *marbleCellLock;
static MarbleCellConfig marblePublished;
#if defined(MARBLE_VOICE_DIAGNOSTICS) && MARBLE_VOICE_DIAGNOSTICS
// The VOICE owner has already seen an authoritative end and a *new*
// ringing epoch. Serialize retirement with user requests for the old call.
extern "C" bool marble_pickup_retire(uint32_t epoch) {
    if (!marbleCellLock || !epoch || !native_xigua_repeat[0]) return false;
    IOLockLock(marbleCellLock);
    auto *p=native_xigua_pickup;
    const bool ok=__atomic_load_n(p+2,__ATOMIC_ACQUIRE)==epoch &&
                  !__atomic_load_n(p+1,__ATOMIC_ACQUIRE) && !__atomic_load_n(p+22,__ATOMIC_ACQUIRE);
    if (ok) {
        native_xigua_repeat[1]=native_xigua_repeat[1]+1;
        native_xigua_repeat[2]=p[18];native_xigua_repeat[3]=p[13];
        native_xigua_repeat[4]=p[19];native_xigua_repeat[5]=p[5];
        for (unsigned i=3;i<24;++i) if (i!=22) p[i]=0;
        __atomic_store_n(p+2,0u,__ATOMIC_RELEASE);
    }
    IOLockUnlock(marbleCellLock);
    return ok;
}
static int controlMarbleVoice SYSCTL_HANDLER_ARGS {
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (!req->newptr || req->newlen!=sizeof(MarbleVoiceCommand) || req->oldptr ||
        !marbleCellLock || !native_xigua_dial[0]) return EINVAL;
    MarbleVoiceCommand cmd={};
    int rc=SYSCTL_IN(req,&cmd,sizeof cmd);
    if (rc || cmd.version!=MARBLE_NET_VERSION || (cmd.operation!=1 && cmd.operation!=2))
        return rc?rc:EINVAL;
    auto *d=native_xigua_dial;
    IOLockLock(marbleCellLock);
    if (cmd.operation==2) {
        if (!__atomic_load_n(d+1,__ATOMIC_ACQUIRE)) rc=ENOENT;
        else __atomic_store_n(d+3,1u,__ATOMIC_RELEASE);
    } else if (__atomic_load_n(d+1,__ATOMIC_ACQUIRE) ||
               __atomic_load_n(native_xigua_pickup+2,__ATOMIC_ACQUIRE)) rc=EALREADY;
    else if (!marblePublished.active || !cmd.generation || cmd.generation!=marblePublished.generation ||
             cmd.wake!=uint32_t(marble_system_sleep[2])) rc=ESTALE;
    else if (native_xigua_voice[9] || native_xigua_voice[15]!=2 || native_xigua_voice[18]!=2 ||
             !native_xigua_voice[38] || native_xigua_voice[24]>0 || !native_xigua_ims[23]) rc=EBUSY;
    else {
        uint64_t ticks=0,ns=0;
        clock_get_uptime(&ticks);
        absolutetime_to_nanoseconds(ticks,&ns);
        d[20]=uint32_t(ns/1000000u);d[21]=cmd.generation;d[22]=cmd.wake;
        __atomic_store_n(d+1,1u,__ATOMIC_RELEASE);
    }
    IOLockUnlock(marbleCellLock);
    return rc;
}
static int controlMarbleIncoming SYSCTL_HANDLER_ARGS {
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    auto *p=native_xigua_pickup;
    if (!req->newptr || req->newlen!=sizeof(MarblePickupCommand) || req->oldptr ||
        !marbleCellLock || !p[0]) return EINVAL;
    MarblePickupCommand cmd={};
    int rc=SYSCTL_IN(req,&cmd,sizeof cmd);
    if (rc || cmd.version!=MARBLE_NET_VERSION || !cmd.epoch || (cmd.operation!=3 && cmd.operation!=4))
        return rc?rc:EINVAL;
    IOLockLock(marbleCellLock);
    const auto requested=__atomic_load_n(p+2,__ATOMIC_ACQUIRE);
    if (cmd.operation==4) {
        if (requested!=cmd.epoch) rc=ESTALE;
        else __atomic_store_n(p+3,1u,__ATOMIC_RELEASE);
    } else if (requested || __atomic_load_n(native_xigua_dial+1,__ATOMIC_ACQUIRE)) rc=EALREADY;
    else if (native_xigua_repeat[0] && (!marble_voice_available || !marble_voice_available())) rc=EBUSY;
    else if (cmd.epoch!=__atomic_load_n(p+1,__ATOMIC_ACQUIRE) || !marblePublished.active ||
             !cmd.generation || cmd.generation!=marblePublished.generation ||
             cmd.wake!=uint32_t(marble_system_sleep[2])) rc=ESTALE;
    else {
        uint64_t ticks=0,ns=0;
        clock_get_uptime(&ticks);absolutetime_to_nanoseconds(ticks,&ns);
        p[15]=uint32_t(ns/1000000u);p[16]=cmd.generation;p[17]=cmd.wake;
        native_xigua_repeat[6]=native_xigua_repeat[6]+1;
        __atomic_store_n(p+2,cmd.epoch,__ATOMIC_RELEASE);
    }
    IOLockUnlock(marbleCellLock);
    return rc;
}
#endif
static int readMarbleCell SYSCTL_HANDLER_ARGS {
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr || !marbleCellLock) return EINVAL;
    IOLockLock(marbleCellLock);
    MarbleCellConfig data=marblePublished;
    IOLockUnlock(marbleCellLock);
    data.version=MARBLE_NET_VERSION;
    data.rx=native_xigua_wan[14];data.tx=native_xigua_wan[16];
    data.rat=uint32_t(native_radio_status[2][7]);
    data.wake=uint32_t(marble_system_sleep[2]);
    data.checks=uint32_t(native_xigua_wds[24]);
    return SYSCTL_OUT(req,&data,sizeof data);
}
static int reportMarbleCell SYSCTL_HANDLER_ARGS {
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (!req->newptr || req->newlen!=sizeof(MarbleCellReport) || req->oldptr) return EINVAL;
    static_assert(sizeof(MarbleCellReport)==32*sizeof(int32_t));
    int32_t words[32]={};
    int rc=SYSCTL_IN(req,words,sizeof words);
    if (rc || words[0]!=MARBLE_NET_VERSION) return rc?rc:EINVAL;
    IOLockLock(marbleCellLock);
    for (unsigned i=0;i<24;++i) native_xigua_service[4+i]=words[i];
    for (unsigned i=0;i<8;++i) native_xigua_ct[i]=words[24+i];
    native_xigua_service[3]=native_xigua_service[3]+1;
    IOLockUnlock(marbleCellLock);
    return 0;
}
SYSCTL_OID_MANUAL(_kern,OID_AUTO,marble_cellular,
    CTLTYPE_OPAQUE|CTLFLAG_RD|CTLFLAG_LOCKED,0,0,readMarbleCell,"S,MarbleCellConfig","Active pdp_ip0 settings");
SYSCTL_OID_MANUAL(_kern,OID_AUTO,marble_cellular_report,
    CTLTYPE_OPAQUE|CTLFLAG_WR|CTLFLAG_LOCKED,0,0,reportMarbleCell,"S,MarbleCellReport","Local network test counters");
#if defined(MARBLE_VOICE_DIAGNOSTICS) && MARBLE_VOICE_DIAGNOSTICS
SYSCTL_OID_MANUAL(_kern,OID_AUTO,marble_voice_test,
    CTLTYPE_OPAQUE|CTLFLAG_WR|CTLFLAG_LOCKED,0,0,controlMarbleVoice,"S,MarbleVoiceCommand","One carrier service call");
SYSCTL_OID_MANUAL(_kern,OID_AUTO,marble_voice_incoming,
    CTLTYPE_OPAQUE|CTLFLAG_WR|CTLFLAG_LOCKED,0,0,controlMarbleIncoming,"S,MarblePickupCommand","One selected incoming call");
#endif
static void startMarbleCell() {
    if (marbleCellLock) return;
    marbleCellLock=IOLockAlloc();
    if (!marbleCellLock) { native_xigua_service[0]=-ENOMEM;return; }
    sysctl_register_oid(&sysctl__kern_marble_cellular);
    sysctl_register_oid(&sysctl__kern_marble_cellular_report);
    // Diagnostic dial and answer controls stay unregistered on iOS 27.
    native_xigua_service[0]=1;
}
extern "C" void marble_cell_config_set(const MarbleCellConfig *value) {
    if (!marbleCellLock) return;
    IOLockLock(marbleCellLock);
    const uint32_t next=marblePublished.generation+1;
    marblePublished=value?*value:MarbleCellConfig{};
    marblePublished.generation=next;
    native_xigua_service[1]=marblePublished.active;
    native_xigua_service[2]=next;
    IOLockUnlock(marbleCellLock);
}
