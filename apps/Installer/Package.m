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
            result = fields;
        }
    }
    archive_read_free(a);
    return result;
}

#ifndef PACKAGE_TEST
// Installation entry point shared with UniXNU's scripts/appsync/appinst.m.
@interface NSObject (Workspace)
+ (id)defaultWorkspace;
- (BOOL)installApplication:(NSURL *)url withOptions:(NSDictionary *)options error:(NSError **)error;
@end

NSString *InstallPackage(NSURL *copy, NSString *bundleID) {
    @try {
        dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
        Class cls = NSClassFromString(@"LSApplicationWorkspace");
        id ws = [cls respondsToSelector:@selector(defaultWorkspace)] ? [cls defaultWorkspace] : nil;
        if (![ws respondsToSelector:@selector(installApplication:withOptions:error:)])
            return @"系统安装服务不可用。";
        NSError *error = nil;
        if ([ws installApplication:copy withOptions:@{@"ApplicationType":@"User",
                 @"CFBundleIdentifier":bundleID} error:&error]) return nil;
        return error ? [NSString stringWithFormat:@"%@\n%@ · %ld", error.localizedDescription,
                        error.domain, (long)error.code] : @"系统拒绝安装此应用。";
    } @catch (NSException *ex) { return ex.reason ?: ex.name; }
}
#else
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
