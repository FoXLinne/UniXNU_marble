// One temporary, explicitly selected board compatibility test. This is a
// SHNGROOT storage manifest, not a signed ticket. Never edit an existing file
// or change trust checks. All counters are metadata only.
#include <libkern/crypto/sha2.h>
volatile int native_xigua_manifest[12];
static int marble_trial_mkdir(proc_t p, user_addr_t scratch, const char *directory)
{
    struct mkdir_args request = {.path = scratch + 0xc00, .mode = 0755};
    int32_t result = 0;
    int err = copyout(directory, request.path, strlen(directory) + 1);
    return err ? err : mkdir(p, &request, &result);
}
// Only reuse this board-owned, single-branch tree. A mismatch is fatal
// to this overlay. Never truncate or repair an existing entry.
static int marble_trial_check(const char *path, bool directory, bool one_child) {
    vfs_context_t vc = vfs_context_current();
    vnode_t vp = NULLVP;
    int err = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW_ANY, &vp, vc);
    if (err) return err;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_uid);
    VATTR_WANTED(&va, va_mode);
    if (directory && one_child) VATTR_WANTED(&va, va_nchildren);
    if (!directory) VATTR_WANTED(&va, va_nlink);
    err = vnode_getattr(vp, &va, vc);
    if (!err && (vnode_vtype(vp) != (directory ? VDIR : VREG) ||
        !VATTR_IS(&va, va_uid, 0) || !VATTR_IS_SUPPORTED(&va, va_mode) ||
        (va.va_mode & 0022) || (!directory && !VATTR_IS(&va, va_nlink, 1)) ||
        (directory && one_child && !VATTR_IS(&va, va_nchildren, 1)))) err = EPERM;
    vnode_put(vp);
    return err;
}
static int marble_trial_probe(proc_t p, user_addr_t scratch, DTEntry chosen,
                              const char *hash, const char *firmware_info, unsigned level)
{
    volatile int *v = native_xigua_manifest;
    const void *input = NULL;
    unsigned size = 0;
    v[0] = 1;
    if (SecureDTGetProperty(chosen, "marble-trial-shngroot", &input, &size) != kSuccess ||
        !input || size != 4096 || memcmp(input, "SHNGROOT\1\0\0\0\3\0\0\0", 16)) return EINVAL;
    const uint8_t *data = input;
    SHA256_CTX ctx;
    uint8_t digest[32];
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, data, 4064);
    SHA256_Final(digest, &ctx);
    if (memcmp(digest, data + 4064, 32)) return EINVAL;
    v[0] = 2;
    const char *const names[] = {"/System", "/Library", "/Caches", "/apticket.der"};
    char point[200], path[224], source[144], temporary[192];
    snprintf(point, sizeof(point), "/private/preboot/%s", hash);
    strlcpy(path, point, sizeof(path));
    unsigned first = 0;
    // Add only the missing branch. Walk down to the first absent directory
    // so no existing sibling at any level is covered by the union view.
    for (unsigned i = 0; i < 4; ++i) {
        if (strlcat(path, names[i], sizeof(path)) >= sizeof(path)) return ENAMETOOLONG;
        if (first != i) continue;
        int err = marble_bb_lookup(path);
        if (err == ENOENT) continue;
        if (err) return err;
        if (i == 3) return EEXIST;
        strlcpy(point, path, sizeof(point));
        ++first;
    }
    v[2] = (int)first;
    v[0] = 3;
    // An existing tree is eligible only after full validation, including the manifest bytes.
    snprintf(source, sizeof(source), "/private/var/marble/modem/trial%u-%02x%02x%02x%02x%02x%02x%02x%02x",
        level,digest[0],digest[1],digest[2],digest[3],digest[4],digest[5],digest[6],digest[7]);
    int err = marble_trial_check("/private/var/marble/modem", true, false);
    if (err) return err;
    err = marble_trial_mkdir(p, scratch, source);
    const bool reuse = err == EEXIST;
    if (err && !reuse) return err;
    v[10] = reuse;
    strlcpy(temporary, source, sizeof(temporary));
    for (unsigned i = first; i < 4; ++i) {
        if ((err = marble_trial_check(temporary, true, reuse))) return err;
        if (strlcat(temporary, names[i], sizeof(temporary)) >= sizeof(temporary)) return ENAMETOOLONG;
        if (!reuse && i != 3 && (err = marble_trial_mkdir(p, scratch, temporary))) return err;
    }
    v[0] = 4;
    vfs_context_t vc = vfs_context_current();
    vnode_t file = NULLVP;
    int closed;
    if (!reuse) {
        err = vnode_open(temporary, O_CREAT | O_EXCL | O_NOFOLLOW_ANY | FWRITE, 0444, 0, &file, vc);
        if (err) return err;
        int resid = 0;
        err = vn_rdwr(UIO_WRITE, file, (caddr_t)(uintptr_t)data, (int)size, 0, UIO_SYSSPACE,
            IO_UNIT, vfs_context_ucred(vc), &resid, vfs_context_proc(vc));
        closed = vnode_close(file, FWRITE, vc);
        if (err || resid || closed) return err ? err : (closed ? closed : EIO);
    }
    if ((err = marble_trial_check(temporary, false, false))) return err;
    file = NULLVP;
    err = vnode_open(temporary, FREAD | O_NOFOLLOW_ANY, 0, 0, &file, vc);
    if (err) return err;
    v[11] = native_gpu_addon_equal(file, data, size, 0444, vc);
    closed = vnode_close(file, FREAD, vc);
    if (closed || !v[11]) return closed ? closed : EIO;
    v[0] = 5;
    native_gpu_addon_mount(p, scratch, 0x400, source, strlen(source)+1,
        point, strlen(point)+1, firmware_info, path, &v[3], &v[4]);
    if (v[4]) return v[4];
    v[0] = 6;
    file = NULLVP;
    err = vnode_open(path, FREAD | O_NOFOLLOW, 0, 0, &file, vc);
    if (err) return err;
    v[5] = !!(vfs_flags(vnode_mount(file)) & MNT_RDONLY);
    v[6] = native_gpu_addon_equal(file, data, size, 0444, vc);
    closed = vnode_close(file, FREAD, vc);
    if (closed || !v[5] || !v[6]) return closed ? closed : EIO;
    v[0] = 7;
    return 0;
}
