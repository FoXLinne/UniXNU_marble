// SPDX-License-Identifier: GPL-3.0-or-later
#import <Foundation/Foundation.h>
#import <dlfcn.h>

// The phone SDK exposes libarchive via a linker stub without C headers.
struct archive; struct archive_entry;
extern struct archive *archive_read_new(void);
extern int archive_read_support_format_zip(struct archive *);
extern int archive_read_open_filename(struct archive *, const char *, size_t);
extern int archive_read_next_header(struct archive *, struct archive_entry **);
extern const char *archive_entry_pathname(struct archive_entry *);
extern ssize_t archive_read_data(struct archive *, void *, size_t);
extern int archive_read_free(struct archive *);

NSDictionary *PackageInfo(NSURL *url) {
    struct archive *a = archive_read_new();
    if (!a) return nil;
    archive_read_support_format_zip(a);
    NSDictionary *result = nil;
    if (!archive_read_open_filename(a, url.fileSystemRepresentation, 65536)) {
        struct archive_entry *e;
        while (archive_read_next_header(a, &e) == 0) {
            const char *path = archive_entry_pathname(e);
            if (!path) continue;
            NSArray *parts = [@(path) componentsSeparatedByString:@"/"];
            if (parts.count != 3 || ![parts[0] isEqual:@"Payload"] ||
                ![parts[1] hasSuffix:@".app"] || ![parts[2] isEqual:@"Info.plist"]) continue;
            NSMutableData *data = [NSMutableData data];
            char buf[16384];
            ssize_t n;
            while ((n = archive_read_data(a, buf, sizeof buf)) > 0 && data.length < 4*1024*1024)
                [data appendBytes:buf length:n];
            if (n != 0) break;
            id info = [NSPropertyListSerialization propertyListWithData:data options:0 format:NULL error:NULL];
            if (![info isKindOfClass:NSDictionary.class] || result) { result = nil; break; }
            NSMutableDictionary *fields = [NSMutableDictionary dictionary];
            for (NSString *k in @[@"CFBundleDisplayName",@"CFBundleName",@"CFBundleIdentifier",
                                   @"CFBundleShortVersionString",@"CFBundleVersion"])
                if ([info[k] isKindOfClass:NSString.class] && [info[k] length]) fields[k] = info[k];
            if (!fields[@"CFBundleIdentifier"]) break;
            NSString *exe = info[@"CFBundleExecutable"];
            if ([exe isKindOfClass:NSString.class] && exe.length && [exe isEqual:exe.lastPathComponent])
                fields[@"ExecutablePath"] = [[@(path) stringByDeletingLastPathComponent] stringByAppendingPathComponent:exe];
            result = fields;
        }
    }
    archive_read_free(a);
    return result;
}

#if !defined(PACKAGE_TEST) && !defined(REPACK_TEST)
typedef void (^InstallResult)(NSString *);
@interface MIInstallOptions : NSObject
- (instancetype)initWithLegacyOptionsDictionary:(NSDictionary *)options;
@end
@interface IXAppInstallCoordinator : NSObject
+ (void)installApplication:(NSURL *)url consumeSource:(BOOL)consume
                   options:(MIInstallOptions *)options
       legacyProgressBlock:(void (^)(NSDictionary *))progress
                completion:(void (^)(NSString *, NSError *))completion;
@end

static NSString *InstallFailure(NSError *error) {
    NSMutableArray *messages = [NSMutableArray array];
    for (NSUInteger i = 0; error && i < 5; ++i) {
        [messages addObject:[NSString stringWithFormat:@"%@\n%@ · %ld",
                             error.localizedDescription, error.domain, (long)error.code]];
        error = error.userInfo[NSUnderlyingErrorKey];
    }
    return [messages componentsJoinedByString:@"\n"];
}

NSString *Repack(NSURL *, NSURL *, NSString *);

static BOOL MissingIdentifier(NSError *error) {
    for (NSUInteger i = 0; error && i < 5; ++i) {
        if ([error.domain isEqual:@"MIInstallerErrorDomain"] && error.code == 63) return YES;
        error = error.userInfo[NSUnderlyingErrorKey];
    }
    return NO;
}

static void Submit(NSURL *copy, NSString *bundleID, BOOL retry, InstallResult finish) {
    @try {
        dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);
        dlopen("/System/Library/PrivateFrameworks/InstallCoordination.framework/InstallCoordination", RTLD_NOW);
        Class coordinator = NSClassFromString(@"IXAppInstallCoordinator");
        Class optionClass = NSClassFromString(@"MIInstallOptions");
        if (![coordinator respondsToSelector:@selector(installApplication:consumeSource:options:legacyProgressBlock:completion:)] ||
            ![optionClass instancesRespondToSelector:@selector(initWithLegacyOptionsDictionary:)]) {
            finish(@"系统安装服务不可用。");
            return;
        }
        MIInstallOptions *options = [[optionClass alloc] initWithLegacyOptionsDictionary:
            @{@"ApplicationType":@"User", @"CFBundleIdentifier":bundleID}];
        [coordinator installApplication:copy consumeSource:!retry options:options
            legacyProgressBlock:nil completion:^(NSString *identifier, NSError *error) {
                if (retry && MissingIdentifier(error)) {
                    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
                        NSURL *updated = [copy.URLByDeletingLastPathComponent URLByAppendingPathComponent:@"update.ipa"];
                        NSString *failure = Repack(copy,updated,bundleID);
                        if (failure) finish(failure);
                        else dispatch_async(dispatch_get_main_queue(), ^{ Submit(updated,bundleID,NO,finish); });
                    });
                } else if (error) finish(InstallFailure(error));
                else if (identifier.length && ![identifier isEqualToString:bundleID]) finish(@"安装服务返回的应用标识与安装包不一致。");
                else finish(nil);
            }];
    } @catch (NSException *ex) { finish(ex.reason ?: ex.name); }
}
void InstallPackage(NSURL *copy, NSString *bundleID, InstallResult finish) {
    Submit(copy,bundleID,YES,finish);
}
#elif defined(PACKAGE_TEST)
int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc != 2) return 2;
        NSDictionary *info = PackageInfo([NSURL fileURLWithPath:@(argv[1])]);
        if (!info) return 1;
        puts([info[@"CFBundleIdentifier"] UTF8String]);
        return 0;
    }
}
#endif
