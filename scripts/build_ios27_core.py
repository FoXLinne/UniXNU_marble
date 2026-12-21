"""Rebuild the 24B119 release LTO core from its XNU translation units."""
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
import build_ios27_gpu_kernel as k

OUT = k.ROOT/'os27/core-build'
SRC = k.ROOT/'xnu-work/158a0b91d6d35e17'


def prepare_power():
    # 24B119 has the low-level CPU park/resume hooks. Reuse the shared
    # root-domain policy and adapt its existing CPU affinity hooks in place.
    shared = (k.DEVICE/'patches/xnu-11417/marble-retained-sleep.patch').read_text()
    root = shared.index('--- a/iokit/Kernel/IOPMrootDomain.cpp\n')
    patches = {
        'IOPMrootDomain.cpp': shared[root:].split('\n--- a/', 1)[0].rstrip('\n') + '\n',
        'IOCPU.cpp': (k.DEVICE/'patches/ios27/IOCPU.patch').read_text(),
    }
    for name, delta in patches.items():
        source = SRC/'iokit/Kernel'/name
        patched = subprocess.run(['patch', '-s', '-f', '-F', '0', '-o', '-', source],
                                 input=delta, capture_output=True, text=True)
        if patched.returncode:
            raise RuntimeError(f'24B119 {name} patch failed: {patched.stderr}')
        unit = OUT/name
        if not unit.exists() or unit.read_text() != patched.stdout:
            unit.write_text(patched.stdout)


def prepare_cache():
    # The native-page implementation is shared with the 22H384 kernel patch.
    patch = (k.DEVICE/'patches/xnu-11417/arm64e.patch').read_text()
    start = patch.index('+__attribute__((used)) const uint32_t cs_native4k_hash_cache_version')
    end = patch.index('+#endif', patch.index('+publish:', start))
    shared = ''.join(line[1:] for line in patch[start:end].splitlines(True) if line.startswith('+'))
    source = (SRC/'bsd/kern/ubc_subr.c').read_text()
    first = source.index('__attribute__((used)) const uint32_t cs_native4k_hash_cache_version')
    last = source.index('#endif', source.index('os_atomic_inc(&cs_native4k_ready_blobs', first))
    shared = shared.replace('int cacheable = 0;', 'const uint8_t *pin;')
    shared = shared.replace('cacheable = cs_native4k_disk_enabled()', 'pin = marble_dyld_pin(blob);\n\tint cacheable = pin && cs_native4k_disk_enabled()')
    shared = shared.replace('md->cs_type, storage)) {', 'md->cs_type, storage) && marble_dyld_match(md, pin, storage, hash_bytes)) {')
    if 'marble_dyld_match(' not in shared:
        raise ValueError('Native page cache interface changed')
    headers = k.DEVICE/'package/ios27-runtime'
    result = source[:first] + '#include "DyldPageCache.h"\n' + shared + source[last:]
    out = OUT/'ubc_subr.c'
    if (not out.exists() or result != out.read_text() or
            any(f.stat().st_mtime > out.stat().st_mtime for f in headers.glob('DyldPage*.h'))):
        out.write_text(result)


def prepare_vfs_union():
    # Unify root SystemOS-over-OS MNT_UNION f_fsid, st_dev, and MNT_ROOTFS across
    # statfs64, getattrlist, stat, and vnode_getfromid so DesktopServicesPriv
    # CFURLCreateFileReferenceURL(file:///) succeeds (fixes Files app SIGSEGV).
    def write_if_changed(name, text):
        unit = OUT/name
        if not unit.exists() or unit.read_text() != text:
            unit.write_text(text)

    # 1. vfs_syscalls.c
    sc = (SRC/'bsd/vfs/vfs_syscalls.c').read_text()
    old_flags = "\tsfs->f_flags = mp->mnt_flag & MNT_VISFLAGMASK;\n"
    new_flags = (
        "\tsfs->f_flags = mp->mnt_flag & MNT_VISFLAGMASK;\n"
        "#if !XNU_TARGET_OS_OSX\n"
        "\tif ((mp->mnt_flag & MNT_UNION) && mp->mnt_vnodecovered != NULLVP && (mp->mnt_vnodecovered->v_flag & VROOT) &&\n"
        "\t    (mp->mnt_vnodecovered->v_mount->mnt_flag & MNT_ROOTFS)) {\n"
        "\t\tsfs->f_flags |= MNT_ROOTFS;\n"
        "\t}\n"
        "#endif\n"
    )
    if old_flags not in sc:
        raise ValueError('vfs_syscalls.c: f_flags anchor not found')
    sc = sc.replace(old_flags, new_flags, 1)

    old_vget_decl = "\tstruct mount *mp = NULL;\n\n\tif ((mp = mount_lookupby_volfsid(volfs_id, 1)) == NULL) {"
    new_vget_decl = "\tstruct mount *mp = NULL;\n\tint union_up_tried = 0;\n\n\tif ((mp = mount_lookupby_volfsid(volfs_id, 1)) == NULL) {"
    if old_vget_decl not in sc:
        raise ValueError('vfs_syscalls.c: vnode_getfromid decl anchor not found')
    sc = sc.replace(old_vget_decl, new_vget_decl, 1)

    old_vget_else = "\t} else {\n\t\tvfs_unbusy(mp);\n\t}\n#else\n\tvfs_unbusy(mp);\n#endif /* CONFIG_UNION_MOUNTS */"
    new_vget_else = (
        "\t} else if (error == ENOENT && !union_up_tried && (mp->mnt_flag & MNT_ROOTFS) &&\n"
        "\t    rootvnode != NULLVP && rootvnode->v_mountedhere != NULL &&\n"
        "\t    (rootvnode->v_mountedhere->mnt_flag & MNT_UNION)) {\n"
        "\t\tstruct mount *ump = rootvnode->v_mountedhere;\n"
        "\t\tunion_up_tried = 1;\n"
        "\t\tvfs_unbusy(mp);\n"
        "\t\tif (vfs_busy(ump, LK_NOWAIT) == 0) {\n"
        "\t\t\tmp = ump;\n"
        "\t\t\tgoto unionget;\n"
        "\t\t}\n"
        "\t} else {\n"
        "\t\tvfs_unbusy(mp);\n"
        "\t}\n#else\n\tvfs_unbusy(mp);\n#endif /* CONFIG_UNION_MOUNTS */"
    )
    if old_vget_else not in sc:
        raise ValueError('vfs_syscalls.c: vnode_getfromid union fallback anchor not found')
    sc = sc.replace(old_vget_else, new_vget_else, 1)
    write_if_changed('vfs_syscalls.c', sc)

    # 2. vfs_attrlist.c
    al = (SRC/'bsd/vfs/vfs_attrlist.c').read_text()
    helper = (
        "static inline fsid_t\n"
        "marble_effective_fsid(struct mount *m)\n"
        "{\n"
        "#if !XNU_TARGET_OS_OSX\n"
        "\tif (m && (m->mnt_flag & MNT_UNION) && m->mnt_vnodecovered != NULLVP &&\n"
        "\t    (m->mnt_vnodecovered->v_flag & VROOT) &&\n"
        "\t    (m->mnt_vnodecovered->v_mount->mnt_flag & MNT_ROOTFS)) {\n"
        "\t\treturn m->mnt_vnodecovered->v_mount->mnt_vfsstat.f_fsid;\n"
        "\t}\n"
        "#endif\n"
        "\treturn m->mnt_vfsstat.f_fsid;\n"
        "}\n\n"
    )
    old_vol_dev = (
        "\tif (alp->commonattr & ATTR_CMN_DEVID) {\n"
        "\t\tATTR_PACK4(ab, mnt->mnt_vfsstat.f_fsid.val[0]);\n"
        "\t\tab.actual.commonattr |= ATTR_CMN_DEVID;\n"
        "\t}\n"
        "\tif (alp->commonattr & ATTR_CMN_FSID) {\n"
        "\t\tATTR_PACK8(ab, mnt->mnt_vfsstat.f_fsid);\n"
        "\t\tab.actual.commonattr |= ATTR_CMN_FSID;\n"
        "\t}"
    )
    new_vol_dev = (
        "\tif (alp->commonattr & ATTR_CMN_DEVID) {\n"
        "\t\tfsid_t efsid = marble_effective_fsid(mnt);\n"
        "\t\tATTR_PACK4(ab, efsid.val[0]);\n"
        "\t\tab.actual.commonattr |= ATTR_CMN_DEVID;\n"
        "\t}\n"
        "\tif (alp->commonattr & ATTR_CMN_FSID) {\n"
        "\t\tfsid_t efsid = marble_effective_fsid(mnt);\n"
        "\t\tATTR_PACK8(ab, efsid);\n"
        "\t\tab.actual.commonattr |= ATTR_CMN_FSID;\n"
        "\t}"
    )
    if old_vol_dev not in al:
        raise ValueError('vfs_attrlist.c: getvolattrlist fsid anchor not found')
    al = al.replace("static int\ngetvolattrlist(", helper + "static int\ngetvolattrlist(", 1)
    al = al.replace(old_vol_dev, new_vol_dev, 1)

    old_cmn_dev = (
        "\tif (alp->commonattr & ATTR_CMN_DEVID) {\n"
        "\t\tif (mp) { /* caller needs real devid */\n"
        "\t\t\tATTR_PACK4((*abp),\n"
        "\t\t\t    mp->mnt_vfsstat.f_fsid.val[0]);\n"
        "\t\t\tabp->actual.commonattr |= ATTR_CMN_DEVID;\n"
        "\t\t} else if (VATTR_IS_ACTIVE(vap, va_fsid) && VATTR_IS_SUPPORTED(vap, va_fsid)) {"
    )
    new_cmn_dev = (
        "\tif (alp->commonattr & ATTR_CMN_DEVID) {\n"
        "\t\tif (mp) { /* caller needs real devid */\n"
        "\t\t\tfsid_t efsid = marble_effective_fsid(mp);\n"
        "\t\t\tATTR_PACK4((*abp), efsid.val[0]);\n"
        "\t\t\tabp->actual.commonattr |= ATTR_CMN_DEVID;\n"
        "\t\t} else if (vp && vp->v_mount && (vp->v_mount->mnt_flag & MNT_UNION) &&\n"
        "\t\t    vp->v_mount->mnt_vnodecovered != NULLVP && (vp->v_mount->mnt_vnodecovered->v_flag & VROOT) &&\n"
        "\t\t    (vp->v_mount->mnt_vnodecovered->v_mount->mnt_flag & MNT_ROOTFS)) {\n"
        "\t\t\tfsid_t efsid = marble_effective_fsid(vp->v_mount);\n"
        "\t\t\tATTR_PACK4((*abp), efsid.val[0]);\n"
        "\t\t\tabp->actual.commonattr |= ATTR_CMN_DEVID;\n"
        "\t\t} else if (VATTR_IS_ACTIVE(vap, va_fsid) && VATTR_IS_SUPPORTED(vap, va_fsid)) {"
    )
    if old_cmn_dev not in al:
        raise ValueError('vfs_attrlist.c: attr_pack_common devid anchor not found')
    al = al.replace(old_cmn_dev, new_cmn_dev, 1)

    old_cmn_fsid = (
        "\tif (alp->commonattr & ATTR_CMN_FSID) {\n"
        "\t\tif (mp) { /* caller needs real fsid */\n"
        "\t\t\tATTR_PACK8((*abp),\n"
        "\t\t\t    mp->mnt_vfsstat.f_fsid);\n"
        "\t\t\tabp->actual.commonattr |= ATTR_CMN_FSID;\n"
        "\t\t} else if (VATTR_IS_SUPPORTED(vap, va_fsid64)) {"
    )
    new_cmn_fsid = (
        "\tif (alp->commonattr & ATTR_CMN_FSID) {\n"
        "\t\tif (mp) { /* caller needs real fsid */\n"
        "\t\t\tfsid_t efsid = marble_effective_fsid(mp);\n"
        "\t\t\tATTR_PACK8((*abp), efsid);\n"
        "\t\t\tabp->actual.commonattr |= ATTR_CMN_FSID;\n"
        "\t\t} else if (vp && vp->v_mount && (vp->v_mount->mnt_flag & MNT_UNION) &&\n"
        "\t\t    vp->v_mount->mnt_vnodecovered != NULLVP && (vp->v_mount->mnt_vnodecovered->v_flag & VROOT) &&\n"
        "\t\t    (vp->v_mount->mnt_vnodecovered->v_mount->mnt_flag & MNT_ROOTFS)) {\n"
        "\t\t\tfsid_t efsid = marble_effective_fsid(vp->v_mount);\n"
        "\t\t\tATTR_PACK8((*abp), efsid);\n"
        "\t\t\tabp->actual.commonattr |= ATTR_CMN_FSID;\n"
        "\t\t} else if (VATTR_IS_SUPPORTED(vap, va_fsid64)) {"
    )
    if old_cmn_fsid not in al:
        raise ValueError('vfs_attrlist.c: attr_pack_common fsid anchor not found')
    al = al.replace(old_cmn_fsid, new_cmn_fsid, 1)
    write_if_changed('vfs_attrlist.c', al)

    # 3. vfs_vnops.c
    vn = (SRC/'bsd/vfs/vfs_vnops.c').read_text()
    old_stat = "\tif (isstat64 != 0) {\n\t\tsb64->st_dev = va.va_fsid;"
    new_stat = (
        "#if !XNU_TARGET_OS_OSX\n"
        "\tif (vp->v_mount && (vp->v_mount->mnt_flag & MNT_UNION) && vp->v_mount->mnt_vnodecovered != NULLVP &&\n"
        "\t    (vp->v_mount->mnt_vnodecovered->v_flag & VROOT) &&\n"
        "\t    (vp->v_mount->mnt_vnodecovered->v_mount->mnt_flag & MNT_ROOTFS)) {\n"
        "\t\tva.va_fsid = vp->v_mount->mnt_vnodecovered->v_mount->mnt_vfsstat.f_fsid.val[0];\n"
        "\t}\n"
        "#endif\n"
        "\tif (isstat64 != 0) {\n\t\tsb64->st_dev = va.va_fsid;"
    )
    if old_stat not in vn:
        raise ValueError('vfs_vnops.c: vn_stat_noauth st_dev anchor not found')
    vn = vn.replace(old_stat, new_stat, 1)
    write_if_changed('vfs_vnops.c', vn)


def prepare_realtime_policy():
    source = (SRC/'osfmk/kern/thread_policy.c').read_text()
    anchor = '\t\tif (info->constraint < info->computation ||'
    if source.count(anchor) != 1:
        raise ValueError('24B119 time constraint validation changed')
    adjustment = """\t\t/* AMCP clips computation at 50 ms in 24 MHz ticks, even when
\t\t * its period and deadline use the local 19.2 MHz counter. */
\t\tif (info->computation > max_rt_quantum &&
\t\t    info->computation == 24000000u / 20 &&
\t\t    info->constraint >= info->computation &&
\t\t    info->period >= info->constraint && info->preemptible &&
\t\t    thread == current_thread()) {
\t\t\tvoid *process = get_bsdtask_info(current_task());
\t\t\tif (process && !strcmp(proc_name_address(process), "audiomxd")) {
\t\t\t\tinfo->computation = max_rt_quantum;
\t\t\t}
\t\t}

"""
    unit = OUT/'thread_policy.c'
    text = source.replace(anchor, adjustment + anchor)
    if not unit.exists() or unit.read_text() != text:
        unit.write_text(text)


def compile_unit(obj):
    record = Path(str(obj) + '.json')
    recipe = json.loads(record.read_text().strip().rstrip(','))
    folder = Path(k.relocate(recipe['directory']))
    dest = OUT/obj.relative_to(k.BASE)
    dest.parent.mkdir(parents=True, exist_ok=True)
    flags = [k.relocate(s) for s in recipe['arguments']]
    src = folder/k.relocate(recipe['file'])
    if obj.name in ('thread_policy.o', 'ubc_subr.o', 'IOCPU.cpo', 'IOPMrootDomain.cpo',
                    'vfs_syscalls.o', 'vfs_attrlist.o', 'vfs_vnops.o'):
        flags[flags.index(str(src))] = str(OUT/src.name)
        flags.extend(['-iquote', str(src.parent), '-I', str(k.DEVICE/'package/ios27-runtime')])
        src = OUT/src.name
    elif obj.name == 'vm_shared_region.o':
        unit = OUT/'vm_shared_region.c'
        text = src.read_text().replace('int shared_region_trace_level = SHARED_REGION_TRACE_DEBUG_LVL;',
                                       'int shared_region_trace_level = SHARED_REGION_TRACE_NONE_LVL;')
        if not unit.exists() or unit.read_text() != text:
            unit.write_text(text)
        flags[flags.index(str(src))] = str(unit)
        flags.extend(['-iquote', str(src.parent)])
        src = unit
    if dest.exists() and dest.stat().st_mtime > max(src.stat().st_mtime, record.stat().st_mtime):
        return dest
    flags[flags.index('-o')+1] = str(dest)
    with dest.with_suffix('.log').open('w') as log:
        result = subprocess.run(flags, cwd=folder, stdout=log, stderr=log)
    if result.returncode:
        dest.unlink(missing_ok=True)
        raise RuntimeError(dest.with_suffix('.log').read_text()[:1400])
    return dest


def build(root=k.ROOT/'os27'):
    global OUT
    OUT = root/'core-build'
    OUT.mkdir(exist_ok=True, parents=True)
    prepare_cache()
    prepare_power()
    prepare_realtime_policy()
    prepare_vfs_union()
    inputs = [k.BASE/k.relocate(s) for s in (k.BASE/'ltolink.filelist').read_text().splitlines() if s]
    with ThreadPoolExecutor(max_workers=9) as pool:
        compiled = list(pool.map(compile_unit, inputs))
    listing = OUT/'ltolink.filelist'
    listing.write_text(''.join(str(o)+'\n' for o in compiled))
    stub = compile_unit(k.BASE/'nonlto.o')
    lto = OUT/'justlto.o'
    if not lto.exists() or max(p.stat().st_mtime for p in compiled + [stub]) > lto.stat().st_mtime:
        subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang++', '-arch', 'arm64e', '-nostdlib', '-r', stub,
                        '-filelist', listing, '-Wl,-mllvm,-inline-threshold=100',
                        '-Wl,-object_path_lto,'+str(lto), '-o', OUT/'justlto.tmp.o'], check=True)
    archive = OUT/'core.a'
    archive.write_bytes((k.LINK/(k.NAME+'.a')).read_bytes())
    subprocess.run(['ar','rcs',archive,lto],check=True)
    return archive


if __name__ == '__main__':
    build()
