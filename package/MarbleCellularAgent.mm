// SPDX-License-Identifier: BSD-2-Clause-Patent
// Board network service for the temporary iOS 27 system. SCDynamicStore is
// a system SPI on this target. Only this session's service keys are written.
#import <Foundation/Foundation.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#import <CoreTelephony/CTSubscriberInfo.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <grp.h>
#include "MarbleCellularService.h"
#include "MarbleCellularProbe.h"
extern "C" {
typedef const struct __SCDynamicStore *Store;
Store SCDynamicStoreCreateWithOptions(CFAllocatorRef,CFStringRef,CFDictionaryRef,void *,void *);
Boolean SCDynamicStoreSetMultiple(Store,CFDictionaryRef,CFArrayRef,CFArrayRef);
CFPropertyListRef SCDynamicStoreCopyValue(Store,CFStringRef);
int SCError(void);
extern const CFStringRef kSCDynamicStoreUseSessionKeys;
extern const CFStringRef kSCEntNetService;
extern const CFStringRef kSCPropNetServicePrimaryRank;
extern const CFStringRef kSCValNetServicePrimaryRankLast;
}
static NSString *const serviceID=@"60130F87-05D3-4D77-B852-E65898B33A18";
static NSString *const iface=@"pdp_ip0";
static NSString *serviceKey(NSString *entity) {
    return [NSString stringWithFormat:@"State:/Network/Service/%@/%@",serviceID,entity];
}
static NSString *ip(uint32_t value) {
    struct in_addr addr={htonl(value)};char buf[INET_ADDRSTRLEN];
    return inet_ntop(AF_INET,&addr,buf,sizeof buf)?[NSString stringWithUTF8String:buf]:nil;
}
static id copyValue(Store s,NSString *key) {
    return CFBridgingRelease(SCDynamicStoreCopyValue(s,(__bridge CFStringRef)key));
}
static uint32_t localAddress() {
    struct ifaddrs *items=nullptr;
    if (getifaddrs(&items)) return 0;
    uint32_t found=0;
    for (auto *i=items;i;i=i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family!=AF_INET || strcmp(i->ifa_name,"pdp_ip0") ||
            (i->ifa_flags&(IFF_RUNNING|IFF_UP))!=(IFF_RUNNING|IFF_UP)) continue;
        auto *v=reinterpret_cast<const sockaddr_in *>(i->ifa_addr);
        found=ntohl(v->sin_addr.s_addr);break;
    }
    freeifaddrs(items);return found;
}
static bool matchingInterface(const MarbleCellConfig &c) {
    return c.active==1 && c.address && c.dns1 && c.gateway && c.mask && c.index &&
        c.mtu>=1280 && c.mtu<=1500 && if_nametoindex("pdp_ip0")==c.index && localAddress()==c.address;
}
static NSDictionary *serviceValues(const MarbleCellConfig &c) {
    NSArray *dns=c.dns2?@[ip(c.dns1),ip(c.dns2)]:@[ip(c.dns1)];
    return @{serviceKey((__bridge NSString *)kSCEntNetService):
               @{(__bridge NSString *)kSCPropNetServicePrimaryRank:(__bridge NSString *)kSCValNetServicePrimaryRankLast},
             serviceKey(@"IPv4"):@{@"InterfaceName":iface,@"Addresses":@[ip(c.address)],
                   @"SubnetMasks":@[ip(c.mask)],@"DestAddresses":@[ip(c.gateway)],@"Router":ip(c.gateway)},
             serviceKey(@"DNS"):@{@"InterfaceName":iface,@"ServerAddresses":dns}};
}
static int readConfig(MarbleCellConfig &c) {
    size_t n=sizeof c;c={};
    if (sysctlbyname(MARBLE_NET_CONFIG,&c,&n,nullptr,0)) return errno;
    return n==sizeof c && c.version==MARBLE_NET_VERSION?0:EPROTO;
}
static void report(MarbleCellReport &r) {
    if (sysctlbyname(MARBLE_NET_REPORT,nullptr,nullptr,&r,sizeof r)) {
        static bool seen=false;
        if (!seen) {fprintf(stderr,"cellular report error %d\n",errno);seen=true;}
    }
}
static int primaryInterface(id dict) {
    if (![dict isKindOfClass:NSDictionary.class]) return 0;
    NSString *name=dict[@"PrimaryInterface"];
    return [name isEqual:iface]?1:([name isEqual:@"en0"]?2:(name?3:0));
}
static void observe(Store s,NSDictionary *values,MarbleCellReport &r) {
    bool exact=true;
    for (NSString *key in values) {
        if (![copyValue(s,key) isEqual:values[key]]) exact=false;
    }
    r.readback=exact;
    id global=copyValue(s,@"State:/Network/Global/IPv4");
    r.primary=primaryInterface(global);
    r.service_primary=r.primary && [global[@"PrimaryService"] isEqual:serviceID];
    id dns=copyValue(s,@"State:/Network/Global/DNS");
    r.dns_match=[dns isKindOfClass:NSDictionary.class] &&
        [dns[@"ServerAddresses"] isEqual:values[serviceKey(@"DNS")][@"ServerAddresses"]];
}
// Read the public interface from a separate, unprivileged process. Only
// publish aggregate service counts and the standardized RAT, never keys.
static int radioReport(bool asStatus=false,bool countSubscribers=false) {
    alarm(12);
    if (setgroups(0,nullptr) || setgid(501) || setuid(501) || geteuid()!=501 || getuid()!=501) return 10;
    @autoreleasepool {
        CTTelephonyNetworkInfo *info=[CTTelephonyNetworkInfo new];
        for (int i=0;i<3;++i) {
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.0]];
            NSDictionary<NSString *,NSString *> *services=info.serviceCurrentRadioAccessTechnology;
            NSString *active=info.dataServiceIdentifier;
            NSString *rat=active.length ? services[active] : nil;
            if (countSubscribers) {
                // This is separate from the per-RAT dictionary. Never ask a
                // subscriber for its identifier, carrier token or phone number.
                if (i<2) continue;
                NSArray<CTSubscriber *> *lines=[CTSubscriberInfo subscribers];
                printf("CoreTelephony subscribers=%ld services=%ld selected=%d matched=%d\n",
                       lines?(long)lines.count:-1L,services?(long)services.count:-1L,
                       active.length>0,rat.length>0);
                return lines?0:2;
            }
            if (asStatus) {
                if (!rat.length && i<2) continue;
                const int code=[rat isEqual:CTRadioAccessTechnologyLTE]?1:
                    [rat isEqual:CTRadioAccessTechnologyNRNSA]?2:
                    [rat isEqual:CTRadioAccessTechnologyNR]?3:(rat.length?4:0);
                // Only aggregate public values cross the child boundary.
                return 0x80 | int(MIN(services.count,7UL)) | (active.length?8:0) | (code<<4);
            }
            const char *name=[rat isEqual:CTRadioAccessTechnologyNR]?"NR":
                [rat isEqual:CTRadioAccessTechnologyNRNSA]?"NRNSA":
                [rat isEqual:CTRadioAccessTechnologyLTE]?"LTE":(rat.length?"other":"none");
            printf("CoreTelephony services=%lu selected=%d rat=%s\n",
                   (unsigned long)services.count,active.length>0,name);
            if (rat.length) return 0;
        }
    }
    return 2;
}
// Sampling is read-only and can never alter
// routing. Reject a completed observation from a previous session or wake.
static void observeRadio(const MarbleCellConfig &c, MarbleCellReport &r) {
    static pid_t child=0;
    static uint32_t wake=0, generation=0;
    static int next=10;
    if (child) {
        int status=0;
        const pid_t rc=waitpid(child,&status,WNOHANG);
        if (!rc || (rc<0 && errno==EINTR)) return;
        child=0;
        if (!r.config_error && wake==c.wake && generation==c.generation) {
            const int code=(rc>0 && WIFEXITED(status))?WEXITSTATUS(status):-1;
            r.ct_services=r.ct_selected=r.ct_rat=-1;
            r.ct_status=EPROTO;
            if (code>=128 && code<208) {
                r.ct_services=code&7; r.ct_selected=(code>>3)&1; r.ct_rat=(code>>4)&7;
                r.ct_status=0;
            }
            ++r.ct_samples;
            r.ct_at_read=r.reads; r.ct_wake=int(wake); r.ct_generation=int(generation);
            next=r.reads+25;
        } else next=r.reads+2;
    }
    if (r.config_error || r.reads<next) return;
    char path[]="/usr/libexec/marble-cellular",arg[]="--radio-status";
    char *args[]={path,arg,nullptr},*env[]={nullptr};
    wake=c.wake; generation=c.generation;
    pid_t pid=0;
    const int error=posix_spawn(&pid,path,nullptr,nullptr,args,env);
    if (!error) child=pid;
    else { r.ct_status=error; next=r.reads+25; }
}
static bool isIconCacheName(NSString *name) {
    NSString *low = name.lowercaseString;
    return [low containsString:@"iconscache"] ||
           [low containsString:@"iconcache"] ||
           [low containsString:@"iconservices"] ||
           [low hasSuffix:@".isdata"] ||
           [low hasSuffix:@".iconscache"];
}
static void clearDirTree(NSFileManager *fm, NSString *dir, unsigned long &removed, unsigned long &failed) {
    BOOL isDir = NO;
    if (![fm fileExistsAtPath:dir isDirectory:&isDir] || !isDir) return;
    NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:dir error:nil];
    for (NSString *name in items) {
        NSString *path = [dir stringByAppendingPathComponent:name];
        if ([fm removeItemAtPath:path error:nil]) {
            ++removed;
        } else {
            ++failed;
        }
    }
}
static void scanForIconCaches(NSFileManager *fm, NSString *root, int depth,
                              unsigned long &removed, unsigned long &failed,
                              NSMutableArray<NSString *> *hits) {
    if (depth < 0) return;
    BOOL isDir = NO;
    if (![fm fileExistsAtPath:root isDirectory:&isDir] || !isDir) return;
    NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:root error:nil];
    for (NSString *name in items) {
        NSString *path = [root stringByAppendingPathComponent:name];
        if (isIconCacheName(name)) {
            [hits addObject:path];
            BOOL subDir = NO;
            if ([fm fileExistsAtPath:path isDirectory:&subDir] && subDir) {
                clearDirTree(fm, path, removed, failed);
            } else {
                if ([fm removeItemAtPath:path error:nil]) ++removed;
                else ++failed;
            }
            continue;
        }
        if (depth > 0) {
            NSDictionary *attrs = [fm attributesOfItemAtPath:path error:nil];
            if ([attrs[NSFileType] isEqual:NSFileTypeDirectory]) {
                scanForIconCaches(fm, path, depth - 1, removed, failed, hits);
            }
        }
    }
}
static unsigned long signalProcessByName(const char *target) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t len = 0;
    if (sysctl(mib, 4, nullptr, &len, nullptr, 0) != 0 || len == 0) return 0;
    size_t cap = len + 4096;
    char *buf = static_cast<char *>(malloc(cap));
    if (!buf) return 0;
    len = cap;
    unsigned long signaled = 0;
    if (sysctl(mib, 4, buf, &len, nullptr, 0) == 0) {
        size_t count = len / sizeof(struct kinfo_proc);
        auto *procs = reinterpret_cast<struct kinfo_proc *>(buf);
        size_t tlen = strlen(target);
        if (tlen > MAXCOMLEN) tlen = MAXCOMLEN;
        for (size_t i = 0; i < count; ++i) {
            if (procs[i].kp_proc.p_pid > 1 &&
                strncmp(procs[i].kp_proc.p_comm, target, tlen) == 0 &&
                (tlen == MAXCOMLEN || procs[i].kp_proc.p_comm[tlen] == '\0')) {
                if (kill(procs[i].kp_proc.p_pid, SIGTERM) == 0) ++signaled;
            }
        }
    }
    free(buf);
    return signaled;
}
static void rebuildIconCacheOnce() {
    const char *stamp = "/private/var/root/.iconcache-rebuilt-v2";
    int fd = open(stamp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return;
    unsigned long removed = 0, failed = 0, containers = 0;
    NSMutableArray<NSString *> *hits = [NSMutableArray new];
    @autoreleasepool {
        NSFileManager *fm = [NSFileManager defaultManager];
        NSArray<NSString *> *containerRoots = @[
            @"/private/var/containers/Shared/SystemGroup",
            @"/private/var/containers/Data/System",
        ];
        for (NSString *croot in containerRoots) {
            NSArray<NSString *> *uuids = [fm contentsOfDirectoryAtPath:croot error:nil];
            for (NSString *u in uuids) {
                NSString *cdir = [croot stringByAppendingPathComponent:u];
                NSString *metaPath = [cdir stringByAppendingPathComponent:
                    @".com.apple.mobile_container_manager.metadata.plist"];
                NSDictionary *meta = [NSDictionary dictionaryWithContentsOfFile:metaPath];
                NSString *ident = [meta[@"MCMMetadataIdentifier"] isKindOfClass:NSString.class]
                    ? meta[@"MCMMetadataIdentifier"] : @"";
                if ([ident.lowercaseString containsString:@"icon"] ||
                    [u.lowercaseString containsString:@"icon"]) {
                    ++containers;
                    [hits addObject:[NSString stringWithFormat:@"container:%@(%@)", u, ident]];
                    clearDirTree(fm, [cdir stringByAppendingPathComponent:@"Library/Caches"], removed, failed);
                    clearDirTree(fm, [cdir stringByAppendingPathComponent:@"tmp"], removed, failed);
                }
            }
        }
        NSArray<NSString *> *directDirs = @[
            @"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache",
            @"/private/var/mobile/Library/Caches/com.apple.IconsCache",
            @"/private/var/mobile/Library/Caches/com.apple.iconservices",
            @"/private/var/mobile/Library/Caches/com.apple.iconservices.store",
            @"/private/var/mobile/Library/Caches/com.apple.SpringBoard/IconCache",
            @"/private/var/db/com.apple.iconservices",
            @"/private/var/tmp/com.apple.iconservices",
        ];
        for (NSString *d in directDirs) {
            BOOL isDir = NO;
            if ([fm fileExistsAtPath:d isDirectory:&isDir] && isDir) {
                [hits addObject:d];
                clearDirTree(fm, d, removed, failed);
            }
        }
        scanForIconCaches(fm, @"/private/var/mobile/Library/Caches", 3, removed, failed, hits);
        scanForIconCaches(fm, @"/private/var/containers/Shared/SystemGroup", 4, removed, failed, hits);
        scanForIconCaches(fm, @"/private/var/containers/Data/System", 4, removed, failed, hits);
        scanForIconCaches(fm, @"/private/var/db", 2, removed, failed, hits);
    }
    unsigned long sigIs = signalProcessByName("iconservicesagent");
    unsigned long sigLsd = signalProcessByName("lsd");
    unsigned long sigSb = signalProcessByName("SpringBoard");
    NSMutableString *msg = [NSMutableString stringWithFormat:
        @"marble-iconcache-rebuild containers=%lu removed=%lu failed=%lu sig_is=%lu sig_lsd=%lu sig_sb=%lu\n",
        containers, removed, failed, sigIs, sigLsd, sigSb];
    for (NSString *h in hits) {
        if (msg.length > 3800) break;
        [msg appendFormat:@"  hit=%@\n", h];
    }
    const char *utf8 = msg.UTF8String;
    if (utf8) {
        size_t n = strlen(utf8);
        (void)write(fd, utf8, n);
        int cfd = open("/dev/console", O_WRONLY | O_NOCTTY);
        if (cfd >= 0) { (void)write(cfd, utf8, n); close(cfd); }
        fprintf(stderr, "%s", utf8);
    }
    close(fd);
}
int main(int argc,char **argv) {
    signal(SIGPIPE,SIG_IGN);
    if (argc==2 && !strcmp(argv[1],"--radio")) return radioReport();
    if (argc==2 && !strcmp(argv[1],"--subscriptions")) return radioReport(false,true);
    if (argc==2 && !strcmp(argv[1],"--radio-status")) return radioReport(true);
    const bool networkOnly = argc == 2 && !strcmp(argv[1], "--network-only");
    if ((!networkOnly && argc != 1) || geteuid() != 0) return 1;
    if (!networkOnly) rebuildIconCacheOnce();
    MarbleCellReport r={};r.version=MARBLE_NET_VERSION;
    Store s=nullptr;NSDictionary *values=nil;
    int retry=0;
    for (;;) {
        @autoreleasepool {
            MarbleCellConfig c={};
            r.config_error=readConfig(c);++r.reads;
            r.active=!r.config_error && c.active;
            r.interface_ok=r.active && matchingInterface(c);
            if (s && (!r.interface_ok || uint32_t(r.generation)!=c.generation)) {
                // Per-session keys vanish with the store even on exit.
                CFRelease(s);s=nullptr;values=nil;
                ++r.withdrawals;r.store=r.posted=r.readback=0;
                r.primary=r.service_primary=r.dns_match=r.verified=0;retry=0;
            }
            r.generation=int(c.generation);
            if (!s && r.interface_ok && retry<=0) {
                NSDictionary *options=@{(__bridge NSString *)kSCDynamicStoreUseSessionKeys:@YES};
                s=SCDynamicStoreCreateWithOptions(nullptr,CFSTR("org.unixnu.marble.cellular"),
                      (__bridge CFDictionaryRef)options,nullptr,nullptr);
                r.store=s!=nullptr;
                if (s) {
                    values=serviceValues(c);
                    bool freeKeys=true;
                    for (NSString *key in values) if (copyValue(s,key)) freeKeys=false;
                    r.posted=freeKeys && SCDynamicStoreSetMultiple(s,(__bridge CFDictionaryRef)values,nullptr,nullptr);
                    r.post_error=r.posted?0:(freeKeys?SCError():EEXIST);
                    if (!r.posted) {CFRelease(s);s=nullptr;values=nil;}
                } else r.post_error=SCError();
                retry=10;
            }
            if (retry>0) --retry;
            if (s && r.posted) {
                observe(s,values,r);
                if (!r.readback && !retry) {
                    CFRelease(s);s=nullptr;values=nil;r.posted=0;r.store=0;retry=3;
                }
            }
            observeRadio(c,r);
            report(r);
        }
        sleep(1);
    }
}
