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
    if obj.name in ('thread_policy.o', 'ubc_subr.o', 'IOCPU.cpo', 'IOPMrootDomain.cpo'):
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
