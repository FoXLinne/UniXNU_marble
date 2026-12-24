// SPDX-License-Identifier: BSD-2-Clause-Patent
// GPU addon installation uses the UniXNU NGPUADD2 format and preserves Data identity.
#include <sys/param.h>
#include <sys/proc_internal.h>
#include <sys/mount_internal.h>
#include <sys/vnode_internal.h>
#include <sys/sysproto.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <kern/kalloc.h>
#include <pexpert/pexpert.h>
volatile int marble_bb_overlay[4];
#include <pexpert/device_tree.h>
volatile int native_xigua_clean[8];
int native_marble_metal_prepare(proc_t, user_addr_t);
extern void native_marble_bluetooth_addon_ready(void);
extern void native_marble_video_start(void) __attribute__((weak_import));
volatile int marble_addon_install_result;
boolean_t native_marble_haptics_vnode(vfs_context_t, vnode_t, struct componentname *);
boolean_t native_marble_haptics_vnode(vfs_context_t context, vnode_t vnode, struct componentname *component)
{
    proc_t process = vfs_context_proc(context);
    if (!process || strcmp(process->p_name, "audiomxd")) return FALSE;
    /* Boot arguments are immutable. Publish the valid bit with the value so
     * concurrent vnode checks can share the result without a sleeping lock. */
    static uint64_t boot_mode;
    uint64_t cached = __atomic_load_n(&boot_mode, __ATOMIC_ACQUIRE);
    if (!cached) {
        uint32_t enabled = 0;
        PE_parse_boot_argn("marble-haptics", &enabled, sizeof(enabled));
        cached = (1ULL << 32) | enabled;
        __atomic_store_n(&boot_mode, cached, __ATOMIC_RELEASE);
    }
    if ((uint32_t)cached < 2) return FALSE;
    char path[MAXPATHLEN];
    int length = sizeof(path);
    if (vn_getpath(vnode, path, &length)) return FALSE;
    if (component)
        return vnode_vtype(vnode) == VDIR && !strcmp(path, "/dev") &&
            ((component->cn_namelen == sizeof("marble-haptics") - 1 &&
              !memcmp(component->cn_nameptr, "marble-haptics", sizeof("marble-haptics") - 1)) ||
             (component->cn_namelen == sizeof("marble-speaker") - 1 &&
              !memcmp(component->cn_nameptr, "marble-speaker", sizeof("marble-speaker") - 1)));
    return vnode_vtype(vnode) == VCHR &&
        (!strcmp(path, "/dev/marble-haptics") || !strcmp(path, "/dev/marble-speaker"));
}
#include "ios27-display/AddonPaths.h"
extern volatile int native_bindfs_boot_mount;
volatile int native_gpu_addon_stage = 0;
volatile int native_gpu_addon_status = -1;
volatile int native_gpu_addon2_stage = 0;
volatile int native_gpu_addon2_status = -1;
volatile int native_gpu_addon3_stage = 0;
volatile int native_gpu_addon3_status = -1;
volatile int marble_haptics_overlay_stage[2];
volatile int marble_haptics_overlay_status[2];
static void
native_gpu_addon_mount_flags(int flags, proc_t p, user_addr_t scratch, user_addr_t offset, const char *source, size_t source_size,
    const char *point, size_t point_size, const char *visible, const char *own, volatile int *stage, volatile int *status)
{
	vnode_t probe = NULLVP;
	int error;
	*stage = 1;
	if (point_size > 0xe0 || source_size > 0x100) {
		*status = ENAMETOOLONG;
		return;
	}
	error = vnode_lookup(source, 0, &probe, vfs_context_current());
	if (error) {
		*status = error;
		return;
	}
	vnode_put(probe);
	probe = NULLVP;
	*stage = 2;
	struct mount_args request = {.type = scratch + offset, .path = scratch + offset + 0x20,
	    .flags = MNT_RDONLY | flags, .data = scratch + offset + 0x100};
	int32_t result = 0;
	if ((error = copyout("bindfs", request.type, 7)) || (error = copyout(point, request.path, point_size)) ||
	    (error = copyout(source, request.data, source_size))) {
		*status = error;
		return;
	}
	native_bindfs_boot_mount = 1;
	error = mount(p, &request, &result);
	native_bindfs_boot_mount = 0;
	if (error) {
		*status = error;
		return;
	}
	*stage = 3;
	/* The union must still show a sealed lower entry next to the owner's. */
	error = vnode_lookup(visible, 0, &probe, vfs_context_current());
	if (!error) {
		vnode_put(probe);
		probe = NULLVP;
		*stage = 4;
		/* ... and the owner's own entry must be visible through it (stage 5). */
		error = vnode_lookup(own, 0, &probe, vfs_context_current());
		if (!error) {
			vnode_put(probe);
			probe = NULLVP;
			*stage = 5;
		}
	}
	*status = error;
}
static void
native_gpu_addon_mount(proc_t p, user_addr_t scratch, user_addr_t offset, const char *source, size_t source_size,
    const char *point, size_t point_size, const char *visible, const char *own, volatile int *stage, volatile int *status)
{
    native_gpu_addon_mount_flags(MNT_UNION, p, scratch, offset, source, source_size,
        point, point_size, visible, own, stage, status);
}

// A boot-only bind must not merge Mav16 leftovers into the verified Mav23 set.
// The host creates the sibling marker only after reading back all 19 files.
static int marble_bb_lookup(const char *path)
{
    vnode_t entry = NULLVP;
    const int rc = vnode_lookup(path, 0, &entry, vfs_context_current());
    if (!rc) vnode_put(entry);
    return rc;
}
static void marble_bb_stock(proc_t p, user_addr_t scratch, const char *firmware, const char *info)
{
    static const char stock[] = "/private/var/marble/modem/stock-v1/Baseband/Mav23";
    volatile int *stats = native_xigua_clean;
    stats[0] = 1;
    stats[1] = marble_bb_lookup("/private/var/marble/modem/stock-v1/verified");
    if (stats[1]) return;
    char point[192], item[224];
    int len = snprintf(point, sizeof(point), "%s/Baseband/Mav23", firmware);
    if (len <= 0 || (size_t)len >= sizeof(point)) { stats[1] = ENAMETOOLONG; return; }
    native_gpu_addon_mount_flags(0, p, scratch, 0x400, stock, sizeof(stock),
        point, (size_t)len + 1, point, info, &stats[0], &stats[1]);
    if (stats[1]) return;
    const char *files[] = {"rpm.mbn", "mba.mbn", "vinyl", "sbl1.mbn", "xbl_cfg.elf", "qdsp6sw.mbn"};
    for (unsigned i = 0; i < sizeof(files) / sizeof(*files); ++i) {
        snprintf(item, sizeof(item), "%s/%s", point, files[i]);
        stats[i + 2] = marble_bb_lookup(item);
    }
}
/* The GPU addon of the boot payload (scripts/make-gpu-addon.py, handed over by the loader as /chosen/memory-map/GpuAddon): every file
 * whose content or mode differs from the mounted Data volume is written there before the addon mounts, so the plugin no longer has to
 * be part of the Data seed and the seed's persistent store survives a plugin rebuild. Missing directories below /private/var/ngpu are
 * created. A malformed addon is refused as a whole; a file that cannot be written keeps its old content.
 * Counters for the boot log: files in the addon (-1 none), files written, files already equal, failures and the last error. */
extern int native_boot_gpu_addon(const uint8_t **, uint64_t *);
#include <libkern/zlib.h>
/* zlib's state, from kalloc with its size in front (the default allocator of the kernel's zlib is not meant for this). */
static voidpf
native_gpu_addon_zalloc(voidpf opaque __unused, uInt items, uInt size)
{
	size_t bytes = (size_t)items * size + 16;
	uint8_t *block = kalloc_data(bytes, Z_WAITOK | Z_ZERO);
	if (!block) {
		return Z_NULL;
	}
	memcpy(block, &bytes, sizeof(bytes));
	return block + 16;
}
static void
native_gpu_addon_zfree(voidpf opaque __unused, voidpf address)
{
	uint8_t *block = (uint8_t *)address - 16;
	size_t bytes = 0;
	memcpy(&bytes, block, sizeof(bytes));
	kfree_data(block, bytes);
}
static int
native_gpu_addon_inflate(const uint8_t *packed, uint64_t packed_size, uint8_t *data, uint64_t size)
{
	z_stream stream;
	memset(&stream, 0, sizeof(stream));
	stream.zalloc = native_gpu_addon_zalloc;
	stream.zfree = native_gpu_addon_zfree;
	stream.next_in = (Bytef *)(uintptr_t)packed;
	stream.avail_in = (uInt)packed_size;
	stream.next_out = data;
	stream.avail_out = (uInt)size;
	if (inflateInit(&stream) != Z_OK) {
		return ENOMEM;
	}
	int result = inflate(&stream, Z_FINISH);
	inflateEnd(&stream);
	return result == Z_STREAM_END && stream.total_out == size && !stream.avail_in ? 0 : EINVAL;
}
volatile int native_gpu_addon_files = -1;
volatile int native_gpu_addon_written = 0;
volatile int native_gpu_addon_same = 0;
volatile int native_gpu_addon_failed = 0;
volatile int native_gpu_addon_error = 0;
static int
native_gpu_addon_equal(vnode_t vp, const uint8_t *data, uint64_t size, uint32_t mode, vfs_context_t ctx)
{
	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	VATTR_WANTED(&va, va_mode);
	if (vnode_getattr(vp, &va, ctx) || va.va_data_size != size || (va.va_mode & 07777) != mode) {
		return 0;
	}
	const uint32_t chunk = 1024 * 1024;
	uint8_t *buffer = kalloc_data(chunk, Z_WAITOK);
	if (!buffer) {
		return 0;
	}
	int equal = 1;
	for (uint64_t at = 0; equal && at < size; at += chunk) {
		int length = (int)(size - at < chunk ? size - at : chunk), resid = 0;
		if (vn_rdwr(UIO_READ, vp, (caddr_t)buffer, length, (off_t)at, UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid,
		    vfs_context_proc(ctx)) || resid || memcmp(buffer, data + at, length)) {
			equal = 0;
		}
	}
	kfree_data(buffer, chunk);
	return equal;
}
#include "MarbleManifestProbe.inc"
static int
native_gpu_addon_write(const char *path, const uint8_t *data, uint64_t size, uint32_t mode, vfs_context_t ctx)
{
	vnode_t vp = NULLVP;
	int error = vnode_open(path, FREAD | O_NOFOLLOW, 0, 0, &vp, ctx);
	if (!error) {
		int equal = native_gpu_addon_equal(vp, data, size, mode, ctx);
		vnode_close(vp, FREAD, ctx);
		vp = NULLVP;
		if (equal) {
			return -1;
		}
	}
	error = vnode_open(path, O_CREAT | O_TRUNC | FWRITE | O_NOFOLLOW, mode, 0, &vp, ctx);
	if (error) {
		return error;
	}
	int resid = 0;
	error = vn_rdwr(UIO_WRITE, vp, (caddr_t)(uintptr_t)data, (int)size, 0, UIO_SYSSPACE, IO_NOAUTH | IO_UNIT, vfs_context_ucred(ctx),
	    &resid, vfs_context_proc(ctx));
	if (!error && resid) {
		error = EIO;
	}
	if (!error) {
		struct vnode_attr va;
		VATTR_INIT(&va);
		VATTR_SET(&va, va_mode, mode);
		VATTR_SET(&va, va_data_size, size);
		error = vnode_setattr(vp, &va, ctx);
	}
	if (!error) {
		error = VNOP_FSYNC(vp, MNT_WAIT, ctx);
	}
	int close_error = vnode_close(vp, FWRITE, ctx);
	return error ? error : close_error;
}
/* Creates the missing parent directories of an addon path with the mkdir syscall, /private/var/ngpu itself included (a Data seed
 * that never had add-gpu-plugin-data.py applied has none). The scratch is one 4 KiB page; the mount arguments end below 0xa00. */
static int
native_gpu_addon_parents(proc_t p, user_addr_t scratch, const char *path)
{
	char parent[192];
	strlcpy(parent, path, sizeof(parent));
	for (size_t i = sizeof("/private/var/ngpu") - 1; parent[i]; ++i) {
		if (parent[i] != '/') {
			continue;
		}
		parent[i] = 0;
		struct mkdir_args request = {.path = scratch + 0xc00, .mode = 0755};
		int32_t result = 0;
		int error = copyout(parent, request.path, i + 1);
		if (!error) {
			error = mkdir(p, &request, &result);
		}
		parent[i] = '/';
		if (error && error != EEXIST) {
			return error;
		}
	}
	return 0;
}
/* Keep each extension and its executable on the same volume as the
 * ExtensionKit registry directory. Bundle roots must not be mount points. */
#define POSTER_ROOT "/private/var/ngpu/posters-local"
#define POSTER_TARGET "/System/Library/ExtensionKit/Extensions"
#define POSTER(app, ext) { POSTER_TARGET "/" #ext ".appex/Info.plist", \
    "/Applications/" #app ".app/Extensions", "/System/Library/AppPlaceholders/" #app ".app" }
static const struct {
    const char *info, *embedded, *placeholder;
} poster_providers[] = {
    POSTER(EmojiPoster, EmojiPosterExtension),
    POSTER(GradientPoster, GradientPosterExtension),
    POSTER(AegirProxyApp, AegirPoster),
    POSTER(KaleidoscopePosterApp, KaleidoscopePoster),
    POSTER(PridePosterApp, PridePosterExtension),
    POSTER(WeatherPosterApp, WeatherPoster),
    POSTER(UnityPosterApp, ExtragalacticPoster),
    POSTER(UnityPosterApp, RhizomePoster),
    POSTER(UnityPosterApp, Unity2025Poster),
    POSTER(UnityPosterApp, UnityPoster),
};
#undef POSTER

static void marble_publish_posters(proc_t process, user_addr_t scratch)
{
    volatile int stage = 0, status = 0;
    const unsigned count = sizeof(poster_providers) / sizeof(poster_providers[0]);
    native_gpu_addon_mount(process, scratch, 0x400, POSTER_ROOT, sizeof(POSTER_ROOT),
        POSTER_TARGET, sizeof(POSTER_TARGET), POSTER_TARGET "/CollectionsPoster.appex/Info.plist",
        poster_providers[0].info, &stage, &status);
    if (status) {
        printf("MarblePosters: ExtensionKit mount=%d/%d\n", stage, status);
        return;
    }
    for (unsigned i = 0; i < count; ++i)
        if (marble_bb_lookup(poster_providers[i].info)) return;
    /* lsd scans Applications, AppPlaceholders, then ExtensionKit. An earlier
     * embedded record wins even when its parent is pending installation.
     * Publish each provider at one path, after all original mounts succeed. */
    static const char empty[] = "/private/var/ngpu/poster-empty-v1";
    if (native_gpu_addon_parents(process, scratch, "/private/var/ngpu/poster-empty-v1/")) return;
    for (unsigned i = 0; i < count; ++i) {
        if (i && !strcmp(poster_providers[i].embedded, poster_providers[i-1].embedded)) continue;
        const char *paths[] = { poster_providers[i].embedded, poster_providers[i].placeholder };
        for (unsigned j = 0; j < 2; ++j) {
            native_gpu_addon_mount_flags(0, process, scratch, 0x400, empty, sizeof(empty),
                paths[j], strlen(paths[j]) + 1, paths[j], poster_providers[i].info, &stage, &status);
            if (status) printf("MarblePosters: %s mask=%d/%d\n", paths[j], stage, status);
        }
    }
}

/* These signed texture resources are too large for the boot addon. Read
 * them from the staged application before publishing ExtensionKit. */
#define POSTER_ART "poster-art/"
#define KALEIDOSCOPE "KaleidoscopePoster.appex/"
static int marble_poster_art(proc_t p, user_addr_t scratch, const char *name,
    const uint8_t *record, uint64_t bytes, vfs_context_t ctx)
{
    char source[192], target[192];
    uint64_t size;
    size_t len = strlen(name);
    if (bytes != sizeof(size) || len < 5 || len > 85 || strchr(name, '/') ||
        strcmp(name + len - 4, ".art")) return EINVAL;
    memcpy(&size, record, sizeof(size));
    if (!size || size > (32ULL << 20)) return EINVAL;
    snprintf(source, sizeof(source), "/Applications/KaleidoscopePosterApp.app/Extensions/" KALEIDOSCOPE "%s", name);
    snprintf(target, sizeof(target), POSTER_ROOT "/" KALEIDOSCOPE "%s", name);
    vnode_t file = NULLVP;
    int error = vnode_open(source, FREAD | O_NOFOLLOW, 0, 0, &file, ctx);
    if (error) return error;
    uint8_t *data = kalloc_data(size, Z_WAITOK);
    int resid = 0;
    error = data ? vn_rdwr(UIO_READ, file, (caddr_t)data, (int)size, 0,
        UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid, p) : ENOMEM;
    vnode_close(file, FREAD, ctx);
    if (!error && resid) error = EIO;
    if (!error) error = native_gpu_addon_parents(p, scratch, target);
    if (!error) error = native_gpu_addon_write(target, data, size, 0644, ctx);
    if (data) kfree_data(data, size);
    return error;
}

#define WALLPAPER_ROOT "/private/var/ngpu/wp24C101"
#define WALLPAPER_DEFAULT "/Collections/iOS_17~iphone.wallpaperCollection/Wallpapers/7565.iOS_17-" \
    MARBLE_WALLPAPER_SIZE "@3x~iphone.wallpaper/"
static void
native_gpu_addon_install(proc_t p, user_addr_t scratch, int *local_posters)
{
	const uint8_t *addon = NULL;
	uint64_t bytes = 0;
	if (!native_boot_gpu_addon(&addon, &bytes)) {
		return;
	}
	uint32_t count = 0;
	uint64_t total = 0;
	if (bytes < 24 || memcmp(addon, "NGPUADD2", 8)) {
		native_gpu_addon_error = EINVAL;
		return;
	}
	memcpy(&count, addon + 8, 4);
	memcpy(&total, addon + 16, 8);
	if (total != bytes || !count || count > 4096) {
		native_gpu_addon_error = EINVAL;
		return;
	}
	/* Validate the whole addon before writing anything. */
	uint64_t at = 24;
	for (uint32_t i = 0; i < count; ++i) {
		uint32_t name_bytes = 0, mode = 0;
		uint64_t size = 0, packed = 0;
		if (bytes - at < 24) {
			native_gpu_addon_error = EINVAL;
			return;
		}
		memcpy(&name_bytes, addon + at, 4);
		memcpy(&mode, addon + at + 4, 4);
		memcpy(&size, addon + at + 8, 8);
		memcpy(&packed, addon + at + 16, 8);
		at += 24;
		uint64_t name_padded = (name_bytes + 7) & ~7ULL, size_padded = (packed + 7) & ~7ULL;
		const char *name = (const char *)(addon + at);
		if (name_bytes < 2 || name_bytes > 160 || bytes - at < name_padded || name[name_bytes - 1] || strnlen(name, name_bytes) != name_bytes - 1 ||
		    name[0] == '/' || (mode & ~0777) || size > INT32_MAX || !packed || packed > INT32_MAX || bytes - at - name_padded < size_padded) {
			native_gpu_addon_error = EINVAL;
			return;
		}
		for (uint32_t k = 0; k + 1 < name_bytes - 1; ++k) {
			if (name[k] == '.' && name[k + 1] == '.') {
				native_gpu_addon_error = EINVAL;
				return;
			}
		}
		if (!strcmp(name, "wp24C101/DefaultWallpapers~iphone.plist")) *local_posters = 1;
		at += name_padded + size_padded;
	}
	if (at != bytes) {
		native_gpu_addon_error = EINVAL;
		return;
	}
	native_gpu_addon_files = (int)count;
	vfs_context_t ctx = vfs_context_current();
	static const char stamp_path[] = "/private/var/ngpu/.addon-stamp";
	static const char sentinel_path[] = "/private/var/ngpu/addons/NativeAdrenoMetal.bundle/NativeAdrenoMetal";
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	for (uint64_t i = 0; i < bytes; ++i) {
		hash = (hash ^ addon[i]) * UINT64_C(0x100000001b3);
	}
	char stamp[64];
	int stamp_len = snprintf(stamp, sizeof(stamp), "NGPUADD2 %u %llu %016llx\n",
	    count, (unsigned long long)total, (unsigned long long)hash);
	unsigned force_sync = 0;
	PE_parse_boot_argn("marble-addon-sync", &force_sync, sizeof(force_sync));
	if (!force_sync && stamp_len > 0 && (size_t)stamp_len < sizeof(stamp)) {
		vnode_t vp = NULLVP;
		if (!vnode_open(stamp_path, FREAD | O_NOFOLLOW, 0, 0, &vp, ctx)) {
			int equal = native_gpu_addon_equal(vp, (const uint8_t *)stamp, (uint64_t)stamp_len, 0644, ctx);
			vnode_close(vp, FREAD, ctx);
			if (equal && (!*local_posters || (!marble_bb_lookup(WALLPAPER_ROOT WALLPAPER_DEFAULT "Background.ca/main.caml") &&
			    !marble_bb_lookup(WALLPAPER_ROOT WALLPAPER_DEFAULT "Floating.ca/main.caml") &&
                !marble_bb_lookup(POSTER_ROOT "/EmojiPosterExtension.appex/EmojiPosterExtension") &&
                !marble_bb_lookup(POSTER_ROOT "/KaleidoscopePoster.appex/zh_CN.lproj")))) {
				vnode_t sentinel = NULLVP;
				if (!vnode_lookup(sentinel_path, 0, &sentinel, ctx)) {
					vnode_put(sentinel);
					native_gpu_addon_same = (int)count;
					return;
				}
			}
		}
	}
	char path[192];
	at = 24;
	for (uint32_t i = 0; i < count; ++i) {
		uint32_t name_bytes = 0, mode = 0;
		uint64_t size = 0, packed = 0;
		memcpy(&name_bytes, addon + at, 4);
		memcpy(&mode, addon + at + 4, 4);
		memcpy(&size, addon + at + 8, 8);
		memcpy(&packed, addon + at + 16, 8);
		at += 24;
		const char *name = (const char *)(addon + at);
		at += (name_bytes + 7) & ~7ULL;
		snprintf(path, sizeof(path), "/private/var/ngpu/%s", name);
		int language_directory = size == 0 && mode == 0755 && name_bytes > sizeof(".lproj/") &&
            (!strncmp(name, "posters-local/", sizeof("posters-local/") - 1) ||
             !strncmp(name, "wp24C101/", sizeof("wp24C101/") - 1)) &&
            !strcmp(name + name_bytes - sizeof(".lproj/"), ".lproj/");
        if (language_directory) {
            int error = native_gpu_addon_parents(p, scratch, path);
            if (error) {
                native_gpu_addon_error = error;
                native_gpu_addon_failed++;
            } else {
                native_gpu_addon_written++;
            }
            at += (packed + 7) & ~7ULL;
            continue;
        }
        uint8_t *data = kalloc_data(size ? size : 1, Z_WAITOK);
        int error = data ? native_gpu_addon_inflate(addon + at, packed, data, size) : ENOMEM;
        if (!error && !strncmp(name, POSTER_ART, sizeof(POSTER_ART) - 1)) {
            error = marble_poster_art(p, scratch, name + sizeof(POSTER_ART) - 1, data, size, ctx);
        } else if (!error) {
            error = native_gpu_addon_write(path, data, size, mode, ctx);
			if (error == ENOENT && !(error = native_gpu_addon_parents(p, scratch, path))) {
				error = native_gpu_addon_write(path, data, size, mode, ctx);
			}
		}
		if (data) {
			kfree_data(data, size ? size : 1);
		}
		if (error < 0) {
			native_gpu_addon_same++;
		} else if (error) {
			native_gpu_addon_failed++;
			native_gpu_addon_error = error;
		} else {
			native_gpu_addon_written++;
		}
		at += (packed + 7) & ~7ULL;
	}
	if (!native_gpu_addon_failed && stamp_len > 0 && (size_t)stamp_len < sizeof(stamp)) {
		(void)native_gpu_addon_write(stamp_path, (const uint8_t *)stamp, (uint64_t)stamp_len, 0644, ctx);
	}
}

int native_marble_metal_prepare(proc_t process, user_addr_t scratch)
{
    unsigned enabled = 0;
    PE_parse_boot_argn("sheng-gpu-addon", &enabled, sizeof(enabled));
    if (!enabled) return 0;
    int local_posters = 0;
    native_gpu_addon_install(process, scratch, &local_posters);
    const int install_error = native_gpu_addon_error ? native_gpu_addon_error :
        native_gpu_addon_files < 1 ? ENOENT : 0;
    __atomic_store_n(&marble_addon_install_result, install_error ? -install_error : 1, __ATOMIC_RELEASE);
    if (install_error) return install_error;
    static const char source[] = "/private/var/ngpu/addons";
    static const char target[] = "/System/Library/Extensions";
    native_gpu_addon_mount(process, scratch, 0x400, source, sizeof(source), target, sizeof(target),
        "/System/Library/Extensions/NativeAdrenoMetal.bundle/Info.plist",
        "/System/Library/Extensions/NativeAdrenoMetal.bundle/NativeAdrenoMetal",
        &native_gpu_addon_stage, &native_gpu_addon_status);
    printf("MarbleMetal: addon files=%d written=%d reused=%d failed=%d mount=%d/%d\n",
        native_gpu_addon_files, native_gpu_addon_written, native_gpu_addon_same,
        native_gpu_addon_failed, native_gpu_addon_stage, native_gpu_addon_status);
    if (native_gpu_addon_status) return native_gpu_addon_status;
    const char *wallpaper_source = local_posters ? WALLPAPER_ROOT : "/private/var/ngpu/wallpaper";
    static const char wallpaper_target[] = "/Library/Wallpaper";
    native_gpu_addon_mount_flags(local_posters ? 0 : MNT_UNION, process, scratch, 0x400,
        wallpaper_source, strlen(wallpaper_source) + 1,
        wallpaper_target, sizeof(wallpaper_target),
        "/Library/Wallpaper/Collections/Stripe.wallpaperCollection/WallpaperCollection.plist",
        "/Library/Wallpaper" WALLPAPER_DEFAULT "Wallpaper.plist",
        &native_gpu_addon2_stage, &native_gpu_addon2_status);
    printf("MarbleMetal: wallpaper mount=%d/%d\n", native_gpu_addon2_stage, native_gpu_addon2_status);
    if (native_gpu_addon2_status) return native_gpu_addon2_status;
    if (local_posters) marble_publish_posters(process, scratch);
    static const char timing_source[] = "/private/var/ngpu/event-timing";
    static const char timing_target[] = "/System/Library/EventTimingProfiles";
    native_gpu_addon_mount(process, scratch, 0x400, timing_source, sizeof(timing_source),
        timing_target, sizeof(timing_target),
        "/System/Library/EventTimingProfiles/" MARBLE_TIMING_MODEL ".Default.plist",
        "/System/Library/EventTimingProfiles/" MARBLE_UI_MODEL ".Default.plist",
        &native_gpu_addon3_stage, &native_gpu_addon3_status);
    printf("MarbleMetal: event timing mount=%d/%d\n", native_gpu_addon3_stage, native_gpu_addon3_status);
    uint32_t bluetooth = 0;
    PE_parse_boot_argn("bluetooth", &bluetooth, sizeof(bluetooth));
    if (bluetooth == 1) {
        static const char library[] = "/private/var/ngpu/bluetooth-lib";
        static const char binaries[] = "/private/var/ngpu/bluetooth-bin";
        native_gpu_addon_mount(process, scratch, 0x400, library, sizeof(library),
            "/usr/lib", sizeof("/usr/lib"), "/usr/lib/dyld", "/usr/lib/QcaBTType0.dylib",
            &marble_bluetooth_overlay_stage[0], &marble_bluetooth_overlay_status[0]);
        if (marble_bluetooth_overlay_status[0]) return marble_bluetooth_overlay_status[0];
        native_gpu_addon_mount(process, scratch, 0x400, binaries, sizeof(binaries),
            "/usr/sbin", sizeof("/usr/sbin"), "/usr/sbin/notifyd", "/usr/sbin/QcaBluetooth.runtime",
            &marble_bluetooth_overlay_stage[1], &marble_bluetooth_overlay_status[1]);
        printf("MarbleBluetooth: library=%d/%d services=%d/%d\n",
            marble_bluetooth_overlay_stage[0], marble_bluetooth_overlay_status[0],
            marble_bluetooth_overlay_stage[1], marble_bluetooth_overlay_status[1]);
        if (marble_bluetooth_overlay_status[1]) return marble_bluetooth_overlay_status[1];
    }
    uint32_t appsync = 0;
    PE_parse_boot_argn("appsync", &appsync, sizeof(appsync));
    if (appsync == 1) {
        static const char library[] = "/private/var/ngpu/appsync/lib";
        static const char libexec[] = "/private/var/ngpu/appsync/libexec";
        static const char helper[] = "/private/var/ngpu/appsync/helper";
        static const char helper_point[] = "/System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc";
        static const char coreservices[] = "/private/var/ngpu/appsync/coreservices";
        static volatile int stages[4], status[4];
        native_gpu_addon_mount(process, scratch, 0x400, library, sizeof(library),
            "/usr/lib", sizeof("/usr/lib"), "/usr/lib/dyld", "/usr/lib/UniXNUAppSync.dylib",
            &stages[0], &status[0]);
        if (status[0]) return status[0];
        native_gpu_addon_mount(process, scratch, 0x400, libexec, sizeof(libexec),
            "/usr/libexec", sizeof("/usr/libexec"), "/usr/libexec/launchd_cache_loader", "/usr/libexec/unixnu-appinst",
            &stages[1], &status[1]);
        native_gpu_addon_mount(process, scratch, 0x400, helper, sizeof(helper),
            helper_point, sizeof(helper_point),
            "/System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc/Info.plist",
            "/System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc/UniXNUAppSync.runtime",
            &stages[2], &status[2]);
        native_gpu_addon_mount(process, scratch, 0x400, coreservices, sizeof(coreservices),
            "/System/Library/CoreServices", sizeof("/System/Library/CoreServices"),
            "/System/Library/CoreServices/SystemVersion.plist",
            "/System/Library/CoreServices/SpringBoard.app/UniXNUAppSync.runtime", &stages[3], &status[3]);
        printf("MarbleAppSync: library=%d/%d installd=%d/%d helper=%d/%d SpringBoard=%d/%d\n",
            stages[0], status[0], stages[1], status[1], stages[2], status[2], stages[3], status[3]);
        for (unsigned i = 1; i < 4; ++i) if (status[i]) return status[i];
    }
    uint32_t wifi_service = 0;
    PE_parse_boot_argn("marble-wifi-service", &wifi_service, sizeof(wifi_service));
    if (wifi_service) {
        static const char wifi_xpc[] = "/private/var/ngpu/xpc";
        static const char wifi_bin[] = "/private/var/ngpu/bin";
        volatile int wifi_stage = 0, wifi_status = -1;
        native_gpu_addon_mount(process, scratch, 0x400, wifi_bin, sizeof(wifi_bin),
            "/usr/libexec", sizeof("/usr/libexec"),
            "/usr/libexec/launchd_cache_loader", "/usr/libexec/unixnu-wpa_supplicant",
            &wifi_stage, &wifi_status);
        printf("MarbleWifi: service binary mount=%d/%d\n", wifi_stage, wifi_status);
        if (wifi_status) return wifi_status;
        native_gpu_addon_mount(process, scratch, 0x400, wifi_xpc, sizeof(wifi_xpc),
            "/System/Library/xpc", sizeof("/System/Library/xpc"),
            "/System/Library/xpc/launchd.plist", "/System/Library/xpc/launchd.plist.sig",
            &wifi_stage, &wifi_status);
        printf("MarbleWifi: launchd cache mount=%d/%d\n", wifi_stage, wifi_status);
        if (wifi_status) return wifi_status;
    }
    uint32_t haptics = 0;
    PE_parse_boot_argn("marble-haptics", &haptics, sizeof(haptics));
    if (haptics >= 2) {
        static const char hal[] = "/private/var/ngpu/haptics-hal";
        static const char tunings[] = "/private/var/ngpu/haptics-tunings";
        // A union mount would expose the stock Bluetooth plug-in again.
        // The wired profile has its own complete HAL tree, including AirPlay.
        static const char wired[] = "/private/var/ngpu/wired-hal";
        unsigned wiredOnly = 0;
        PE_parse_boot_argn("marble-power", &wiredOnly, sizeof(wiredOnly));
        native_gpu_addon_mount_flags(wiredOnly ? 0 : MNT_UNION, process, scratch, 0x400,
            wiredOnly ? wired : hal, wiredOnly ? sizeof(wired) : sizeof(hal),
            "/System/Library/Audio/Plug-Ins/HAL", sizeof("/System/Library/Audio/Plug-Ins/HAL"),
            "/System/Library/Audio/Plug-Ins/HAL/AirPlayHalogen.driver/Info.plist",
            "/System/Library/Audio/Plug-Ins/HAL/MarbleHaptics.driver/Info.plist",
            &marble_haptics_overlay_stage[0], &marble_haptics_overlay_status[0]);
        if (marble_haptics_overlay_status[0]) return marble_haptics_overlay_status[0];
        native_gpu_addon_mount(process, scratch, 0x400, tunings, sizeof(tunings),
            "/Library/Audio/Tunings", sizeof("/Library/Audio/Tunings"),
            "/Library/Audio/Tunings/" MARBLE_TIMING_MODEL "/Haptics/hapticengineconfig.plist",
            "/Library/Audio/Tunings/" MARBLE_UI_MODEL "/Haptics/hapticengineconfig.plist",
            &marble_haptics_overlay_stage[1], &marble_haptics_overlay_status[1]);
        printf("MarbleHaptics: HAL overlay=%d/%d tunings=%d/%d\n",
            marble_haptics_overlay_stage[0], marble_haptics_overlay_status[0],
            marble_haptics_overlay_stage[1], marble_haptics_overlay_status[1]);
        if (marble_haptics_overlay_status[1]) return marble_haptics_overlay_status[1];
    }
    if (native_marble_video_start) native_marble_video_start();
    uint32_t modem = 0;
    PE_parse_boot_argn("marble-modem", &modem, sizeof(modem));
    if (modem == 1) {
        uint32_t level = 0;
        PE_parse_boot_argn("marble-ipa-stage", &level, sizeof(level));
        volatile int *bb = marble_bb_overlay;
        static const char point[] = "/usr/standalone/firmware";
        static const char lower[] = "/usr/standalone/firmware/SmartIOFirmwareT7000.bin";
        DTEntry product = NULL, chosen = NULL;
        const void *value = NULL;
        unsigned size = 0;
        bb[2] = -1;
        if (level >= 34 &&
            SecureDTLookupEntry(NULL, "/product", &product) == kSuccess &&
            SecureDTGetProperty(product, "baseband-chipset", &value, &size) == kSuccess &&
            size == sizeof("mav23") && !memcmp(value, "mav23", size)) {
            // Coachz uses the same bbfw at the personalized and standalone
            // paths. Reuse the board's existing preboot copy, read only.
            bb[0] = 23;
            bb[3] = ENOENT;
            if (SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
                SecureDTGetProperty(chosen, "boot-manifest-hash", &value, &size) == kSuccess &&
                size == 48) {
                char hash[97], firmware_source[192], info[240];
                for (unsigned i = 0; i < size; ++i)
                    snprintf(hash + 2 * i, 3, "%02X", ((const uint8_t *)value)[i]);
                snprintf(firmware_source, sizeof(firmware_source), "/private/preboot/%s/usr/local/standalone/firmware", hash);
                snprintf(info, sizeof(info), "%s/Baseband/Mav23/Info.plist", firmware_source);
                vnode_t file = NULLVP;
                bb[3] = vnode_lookup(info, 0, &file, vfs_context_current());
                if (!bb[3]) {
                    vnode_put(file);
                    if (level == 98)
                        native_xigua_manifest[1] = marble_trial_probe(process, scratch, chosen, hash, info, level);
                    if (level >= 37) marble_bb_stock(process, scratch, firmware_source, info);
                    native_gpu_addon_mount(process, scratch, 0x400, firmware_source, strlen(firmware_source) + 1,
                        point, sizeof(point), lower, "/usr/standalone/firmware/Baseband/Mav23/Info.plist",
                        &bb[1], &bb[2]);
                }
            }
        }
    }
    return native_gpu_addon3_status;
}
