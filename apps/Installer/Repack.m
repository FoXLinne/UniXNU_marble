// SPDX-License-Identifier: AGPL-3.0-or-later
#import <Foundation/Foundation.h>
#include <sys/stat.h>
#include <stdio.h>

struct archive; struct archive_entry;
extern struct archive *archive_read_new(void), *archive_write_new(void);
extern int archive_read_support_format_zip(struct archive *);
extern int archive_read_open_filename(struct archive *, const char *, size_t);
extern int archive_read_next_header(struct archive *, struct archive_entry **);
extern const char *archive_entry_pathname(struct archive_entry *);
extern mode_t archive_entry_filetype(struct archive_entry *);
extern void archive_entry_set_size(struct archive_entry *, int64_t);
extern ssize_t archive_read_data(struct archive *, void *, size_t);
extern int archive_read_free(struct archive *);
extern int archive_write_set_format_zip(struct archive *);
extern int archive_write_set_options(struct archive *, const char *);
extern int archive_write_open_filename(struct archive *, const char *);
extern int archive_write_header(struct archive *, struct archive_entry *);
extern ssize_t archive_write_data(struct archive *, const void *, size_t);
extern int archive_write_finish_entry(struct archive *);
extern int archive_write_close(struct archive *);
extern int archive_write_free(struct archive *);
extern int installer_sign(const char *, const char *, const char *, char *, size_t);
extern NSDictionary *PackageInfo(NSURL *);

static struct archive *Reader(NSURL *url) {
    struct archive *a = archive_read_new();
    if (!a) return NULL;
    if (archive_read_support_format_zip(a) || archive_read_open_filename(a,url.fileSystemRepresentation,65536)) {
        archive_read_free(a);
        return NULL;
    }
    return a;
}

// Archive paths are compared as strings. Only the main executable is materialized,
// at a fixed private path chosen by the installer.
static BOOL Extract(NSURL *source, NSString *path, NSURL *exe) {
    struct archive *a = Reader(source);
    if (!a) return NO;
    struct archive_entry *entry;
    BOOL ok = NO;
    while (archive_read_next_header(a,&entry) == 0) {
        const char *name = archive_entry_pathname(entry);
        if (!name || strcmp(name,path.UTF8String)) continue;
        if (archive_entry_filetype(entry) != S_IFREG) break;
        FILE *f = fopen(exe.fileSystemRepresentation,"wb");
        if (!f) break;
        char buf[65536];
        ssize_t n;
        while ((n = archive_read_data(a,buf,sizeof buf)) > 0)
            if (fwrite(buf,1,n,f) != n) break;
        ok = fclose(f) == 0 && n == 0;
        break;
    }
    archive_read_free(a);
    return ok;
}

static BOOL Rewrite(NSURL *source, NSString *path, NSURL *exe, NSURL *result) {
    struct archive *a = Reader(source);
    if (!a) return NO;
    struct archive *out = archive_write_new();
    BOOL ok = NO, replaced = NO;
    struct archive_entry *entry;
    int status;
    char buf[65536];
    if (!out || archive_write_set_format_zip(out) ||
        archive_write_set_options(out,"zip:compression=store") ||
        archive_write_open_filename(out,result.fileSystemRepresentation)) goto done;
    while ((status = archive_read_next_header(a,&entry)) == 0) {
        const char *name = archive_entry_pathname(entry);
        if (!name) goto done;
        if (strcmp(name,path.UTF8String) == 0) {
            if (replaced) goto done;
            struct stat info;
            if (stat(exe.fileSystemRepresentation,&info)) goto done;
            archive_entry_set_size(entry,info.st_size);
            if (archive_write_header(out,entry)) goto done;
            FILE *f = fopen(exe.fileSystemRepresentation,"rb");
            if (!f) goto done;
            size_t n;
            while ((n = fread(buf,1,sizeof buf,f)))
                if (archive_write_data(out,buf,n) != n) break;
            replaced = !n && !ferror(f);
            fclose(f);
            if (!replaced) goto done;
        } else {
            if (archive_write_header(out,entry)) goto done;
            ssize_t n;
            while ((n = archive_read_data(a,buf,sizeof buf)) > 0)
                if (archive_write_data(out,buf,n) != n) goto done;
            if (n < 0) goto done;
        }
        if (archive_write_finish_entry(out)) goto done;
    }
    ok = status == 1 && replaced && archive_write_close(out) == 0;
done:
    if (out) archive_write_free(out);
    archive_read_free(a);
    return ok;
}

NSString *Repack(NSURL *source, NSURL *output, NSString *identifier) {
    NSDictionary *info = PackageInfo(source);
    NSString *path = info[@"ExecutablePath"];
    if (!path || ![identifier isEqual:info[@"CFBundleIdentifier"]]) return @"无法定位安装包中的主程序。";
    NSURL *dir = output.URLByDeletingLastPathComponent;
    NSURL *exe = [dir URLByAppendingPathComponent:@"Executable"];
    NSURL *rights = [dir URLByAppendingPathComponent:@"Identifier.plist"];
    if (!Extract(source,path,exe)) return @"读取主程序失败，请检查可用空间。";
    if (![@{@"application-identifier":identifier} writeToURL:rights atomically:YES]) return @"写入应用标识失败。";
    char message[1024] = {};
    if (installer_sign(exe.fileSystemRepresentation,rights.fileSystemRepresentation,identifier.UTF8String,message,sizeof message))
        return [NSString stringWithFormat:@"签名失败：%s",message];
    if (!Rewrite(source,path,exe,output)) return @"生成安装副本失败，请检查可用空间。";
    return nil;
}
#ifdef REPACK_TEST
int main(int argc,char **argv) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:@(argv[1])];
        NSString *err = Repack(url,[NSURL fileURLWithPath:@(argv[2])],PackageInfo(url)[@"CFBundleIdentifier"]);
        if (err) NSLog(@"%@",err);
        return err ? 1 : 0;
    }
}
#endif
