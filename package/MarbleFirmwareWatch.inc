// SPDX-License-Identifier: BSD-2-Clause-Patent
// Temporary boot diagnosis for iOS 18's BBUpdater. The observer cannot
// change access decisions. Only count opens in the two firmware trees.
// Never retain paths, process names, subscriber information or file contents.
extern "C" { extern volatile int native_xigua_manifest[12]; }
static kauth_listener_t bbFirmwareWatch;
static int bbFirmwareDidOpen(kauth_cred_t,void *,kauth_action_t action,uintptr_t,uintptr_t path,
                             uintptr_t,uintptr_t) {
    if (action!=KAUTH_FILEOP_OPEN || !path) return KAUTH_RESULT_DEFER;
    const auto *s=reinterpret_cast<const char *>(path);
    if (*s!='/') return KAUTH_RESULT_DEFER;
    unsigned root=0;
    if (!strncmp(s,"/usr/standalone/firmware/",25)) root=1;
    else if (!strncmp(s,"/private/preboot/",17) || !strncmp(s,"/private/var/preboot/",21) ||
             !strncmp(s,"/System/Volumes/Preboot/",24)) root=2;
    else if (!strncmp(s,"/private/var/marble/modem/standalone/",37)) root=3;
    else if (!strncmp(s,"/private/var/marble/modem/stock-v1/",sizeof("/private/var/marble/modem/stock-v1/")-1)) root=4;
    if (native_xigua_manifest[0] && (root==2 ||
        !strncmp(s,"/private/var/marble/modem/trial",sizeof("/private/var/marble/modem/trial")-1))) {
        const char suffix[]="/apticket.der";
        const size_t n=strlen(s);
        if (n>=sizeof(suffix)-1 && !memcmp(s+n-(sizeof(suffix)-1),suffix,sizeof(suffix)-1)) {
            char owner[32]={};
            proc_selfname(owner,sizeof owner);
            const unsigned field=!strcmp(owner,"CommCenter")?7:(!strncmp(owner,"BBUpdater",9)?8:9);
            __atomic_fetch_add(native_xigua_manifest+field,1,__ATOMIC_RELAXED);
        }
    }
    if (!root) return KAUTH_RESULT_DEFER;
    const char *part=nullptr;
    for (const char *p=s;*p;++p) if (*p=='/' && !strncmp(p,"/Baseband/",10)) {part=p+10;break;}
    if (!part) return KAUTH_RESULT_DEFER;
    auto *v=native_xigua_fwopen;
    __atomic_fetch_add(root==4?native_xigua_fwextra:v+root,1u,__ATOMIC_RELAXED);
    const unsigned chipset=!strncmp(part,"Mav23",5)?4:(!strncmp(part,"Mav16",5)?5:6);
    __atomic_fetch_add(v+chipset,1u,__ATOMIC_RELAXED);
    const char *name=part;
    for (const char *p=part;*p;++p) if (*p=='/') name=p+1;
    if (!strcmp(name,"rpm.mbn")) __atomic_fetch_add(native_xigua_fwextra+1,1u,__ATOMIC_RELAXED);
    if (!strcmp(name,"mba.mbn")) __atomic_fetch_add(native_xigua_fwextra+2,1u,__ATOMIC_RELAXED);
    const char *known[]={"Info.plist","Options.plist","sbl1.mbn","restoresbl1.mbn","xbl_cfg.elf",
                         "xbl_support.elf","multi_image.mbn","multi_image_qti.mbn","apps.mbn"};
    unsigned kind=0;
    while (kind<sizeof known/sizeof *known && strcmp(name,known[kind])) ++kind;
    __atomic_fetch_add(v+7+kind,1u,__ATOMIC_RELAXED);
    char task[32]={};
    proc_selfname(task,sizeof task);
    const unsigned owner=!strcmp(task,"CommCenter")?17:(!strncmp(task,"BBUpdater",9)?18:19);
    __atomic_fetch_add(v+owner,1u,__ATOMIC_RELAXED);
    return KAUTH_RESULT_DEFER;
}
static void bbWatchStart() {
    if (bbFirmwareWatch) return;
    bbFirmwareWatch=kauth_listen_scope(KAUTH_SCOPE_FILEOP,bbFirmwareDidOpen,nullptr);
    native_xigua_fwopen[0]=bbFirmwareWatch?1:3;
}
static void bbWatchStop() {
    if (!bbFirmwareWatch) return;
    kauth_unlisten_scope(bbFirmwareWatch);bbFirmwareWatch=nullptr;
    native_xigua_fwopen[0]=2;
}
