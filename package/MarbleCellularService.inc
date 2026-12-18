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
static void startMarbleCell() {
    if (marbleCellLock) return;
    marbleCellLock=IOLockAlloc();
    if (!marbleCellLock) { native_xigua_service[0]=-ENOMEM;return; }
    sysctl_register_oid(&sysctl__kern_marble_cellular);
    sysctl_register_oid(&sysctl__kern_marble_cellular_report);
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
