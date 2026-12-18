#!/usr/bin/env python3
"""Build a reproducible, local-only AudioReach handset graph from a stock vendor EROFS image."""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

REVISION = '49cabef6adee2939530591220537d563519866dc'
INPUTS = {'Forte_acdb_cal.acdb': 'dbc60be1796963bea9c6ef29ac472f47ebc01b9c7ca8dfae9cb617df1b8c4349',
          'Forte_workspaceFileXml.qwsp': '917813f84c9c050b728a6c859505c3f2f5bff3babcdd48c4feafe7218690e916'}
SG = {'rx': (2, 0x45, 0x44, 0x41, 0x40), 'tx': (0x3f, 0x3e, 0x39)}
PACK_SHA = '62a7133ce54113b04184036b78740fbd372905839ea2bebdec3e8df69693732b'
ROUTES = {
    'single': (0x3e, 65536, PACK_SHA),
    'dual': (0xb1, 98304, '869690ef47ecf9379d07ae152b47ef8bdd4c8ed14a1382857c36af76ff1d804a'),
    'rve': (0x145, 98304, 'c79a93d006a32fb8207a24e90ca106c25ed5853a05ef7af8c8304b345a793527'),
}
VAD_MODEL = 'etc/acdbdata/nn_vad_models/fai__3.0.0_0.0__eai_1.36_enpu2.pmd'
VAD_SHA = '5908aacb8e6007ffa3e5cd77a6aeb0483f6cb9cbf9e53696317363098a60cbb0'


def checked(ok, why):
    if not ok:
        raise ValueError(why)


def params(data):
    offset = 0
    while offset < len(data):
        checked(len(data) - offset >= 16, 'short parameter header')
        module, pid, size, status = struct.unpack_from('<4I', data, offset)
        offset += 16
        rounded = (size + 7) & ~7
        checked(module and pid and not status and rounded <= len(data) - offset, 'invalid APM parameter')
        yield module, pid, data[offset:offset + size]
        offset += rounded


def sections(work, direction, route='single'):
    ids = [0xb0000000 | x for x in SG[direction]]
    if direction == 'tx':
        ids[1] = 0xb0000000 | ROUTES[route][0]
    graph = (work / (direction + '.open')).read_bytes()
    found, modules = [], {}
    for module, pid, body in params(graph):
        if module == 1 and pid == 0x08001001:
            count, sg = struct.unpack_from('<II', body)
            checked(count == 1, 'unexpected subgraph count')
            found.append(sg)
        if module == 1 and pid == 0x08001002:
            count, = struct.unpack_from('<I', body)
            at = 4
            for _ in range(count):
                sg, _, n = struct.unpack_from('<III', body, at)
                at += 12
                checked(sg in ids and 0 < n <= 64, 'invalid module array')
                for _ in range(n):
                    mid, iid = struct.unpack_from('<II', body, at)
                    checked(iid not in modules, 'duplicate module instance')
                    modules[iid] = mid
                    at += 8
            checked(at == len(body), 'module array has trailing bytes')
    checked(found == ids, 'unexpected handset subgraphs')
    endpoint, expected, rate, width = ((0x428f, 0x0700100e, 96000, 0x30020) if direction == 'rx'
                                       else (0x43af, 0x07001024, 48000, 0x10010))
    checked(modules.get(endpoint) == expected, 'wrong handset endpoint')
    config = (work / (direction + '.config')).read_bytes()
    formats = [v for m, p, v in params(config) if m == endpoint and p == 0x08001017]
    checked(formats == [struct.pack('<3I', rate, width, 1)], 'wrong hardware format')
    raw = (work / (direction + '.persistent')).read_bytes()
    persistent = []
    at, seen = 0, set()
    while at < len(raw):
        sg, size = struct.unpack_from('<II', raw, at)
        at += 8
        checked(sg in ids and sg not in seen and 0 < size <= len(raw) - at, 'invalid calibration block')
        seen.add(sg)
        blob = raw[at:at + size]
        checked([(m, p) for m, p, _ in params(blob)] == [(4, 0x08001163)], 'invalid calibration type')
        persistent.append(blob)
        at += size
    checked(len(persistent) == (3 if direction == 'rx' else 2), 'missing calibration')
    sglist = struct.pack('<5I', 1, 0x08001005, 4 * (len(ids) + 1), 0, len(ids)) + struct.pack('<%dI' % len(ids), *ids)
    return graph, config, sglist, persistent


def assemble(work, route='single'):
    rx, tx = sections(work, 'rx'), sections(work, 'tx', route)
    capacity = ROUTES[route][1]
    # Every region including the five persistent ones has an independent,
    # cache-line-aligned location until the last unregister completes.
    blobs = [rx[0], tx[0], rx[1], tx[1], rx[2], tx[2], *rx[3], *tx[3]]
    pack = bytearray(128)
    struct.pack_into('<8sII', pack, 0, b'MVOICE01', len(blobs), capacity)
    for i, blob in enumerate(blobs):
        checked(blob and len(blob) % 8 == 0, 'misaligned APM data')
        pack.extend(bytes(-len(pack) % 64))
        struct.pack_into('<II', pack, 16 + i * 8, len(pack), len(blob))
        pack.extend(blob)
    checked(len(pack) <= capacity - 512, 'insufficient control scratch space')
    return bytes(pack) + bytes(capacity - len(pack))


def build(vendor, library, out, route='single'):
    commit = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=library, text=True).strip()
    checked(commit == REVISION, 'unexpected AudioReach graphservices revision')
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        for name, sha in INPUTS.items():
            data = subprocess.check_output(['dump.erofs', '--cat', '--path=/etc/acdbdata/Forte/' + name, vendor])
            checked(hashlib.sha256(data).hexdigest() == sha, 'unexpected Forte input ' + name)
            (work / name).write_bytes(data)
        if route == 'rve':
            # ACDB silently returns a shorter persistent block when this
            # external model is absent. Require the stock file and full graph.
            model = subprocess.check_output(['dump.erofs', '--cat', '--path=/' + VAD_MODEL, vendor])
            checked(hashlib.sha256(model).hexdigest() == VAD_SHA, 'unexpected Forte VAD model')
            dest = work / 'vendor' / VAD_MODEL
            dest.parent.mkdir(parents=True)
            dest.write_bytes(model)
        osal = library / 'ar_osal/src/linux'
        sources = sorted((library / 'acdb/src').glob('*.c'))
        io = osal / 'ar_osal_file_io.c'
        if route == 'rve':
            # The C library requests an Android absolute pathname. Redirect
            # only this one name inside the temporary extraction directory.
            text = io.read_text()
            entry = 'uint32_t access)\n{\n'
            checked(text.count(entry) == 1, 'unexpected graphservices file API')
            io = work / 'ar_osal_file_io.c'
            io.write_text('#include <string.h>\n' + text.replace(entry, entry +
                          f'    if (path && !strcmp(path, "/vendor/{VAD_MODEL}")) ++path;\n'))
        sources.append(io)
        sources += [osal / ('ar_osal_' + x + '.c') for x in ('heap', 'log', 'mem_op', 'mutex', 'string')]
        program = work / 'extract'
        subprocess.run(['clang', '-O1', '-std=gnu11', '-DLINUX_ENABLED', '-DAR_OSAL_USE_SYSLOG',
                        '-Wno-incompatible-pointer-types', '-Wno-incompatible-function-pointer-types',
                        '-Wno-int-conversion', '-Wno-implicit-function-declaration', '-Wno-address-of-packed-member',
                        '-Wno-deprecated-declarations', '-Wno-tautological-constant-out-of-range-compare',
                        '-Iacdb/api', '-Iacdb/inc', '-Iar_osal/api', *sources,
                        Path(__file__).resolve().with_name('extract_marble_voice_acdb.c'), '-o', program],
                       cwd=library, check=True)
        subprocess.run([program, route], cwd=work, check=True)
        packed = assemble(work, route)
    sha = hashlib.sha256(packed).hexdigest()
    print('handset', route, len(packed), 'sha256', sha)
    checked(sha == ROUTES[route][2], 'unexpected handset graph digest')
    with out.open('xb') as f:
        f.write(packed)


def processing_probes(data):
    """Keep each module's original ports, container and relevant VCPM tag.

    These open/close-only graphs isolate a failed TX subgraph. They are
    never used to carry a call or as a replacement for the hardware path.
    """
    offset, size = struct.unpack_from('<II', data, 24)
    checked(size == 3440, 'unexpected uplink size')
    group = list(params(data[offset + 1360:offset + 2784]))
    checked([(m, p) for m, p, _ in group] ==
            [(1, 0x08001000 + i) for i in (1, 0, 2, 3, 4, 0x61)] + [(4, 0x08001162)],
            'unexpected uplink processing group')
    mods, props, links = (group[i][2] for i in (2, 3, 4))
    checked(struct.unpack_from('<4I', mods) == (1, 0xb000003e, 0xe000004c, 18) and
            len(mods) == 16 + 18 * 8 and len(props) == 4 + 18 * 24, 'invalid TX module table')
    modules = list(struct.iter_unpack('<II', mods[16:]))
    edges = list(struct.iter_unpack('<4I', links[4:]))
    checked(len(edges) == 22 and struct.unpack_from('<I', links)[0] == len(edges), 'invalid TX edges')
    for i, (_, iid) in enumerate(modules):
        checked(struct.unpack_from('<4I', props, 4 + i*24) == (iid, 1, 0x08001015, 8),
                'unexpected TX port configuration')

    def param(index, body=None):
        m, pid, original = group[index]
        if body is None:
            body = original
        return struct.pack('<4I', m, pid, len(body), 0) + body + bytes(-len(body) % 8)

    def subset(indices, connected=True, tagged=True):
        ids = {modules[i][1] for i in indices}
        table = mods[:12] + struct.pack('<I', len(ids))
        ports = struct.pack('<I', len(ids))
        for i in indices:
            table += struct.pack('<2I', *modules[i])
            ports += props[4+i*24:4+(i+1)*24]
        blob = param(0) + param(1) + param(2, table) + param(3, ports)
        keep = [e for e in edges if e[0] in ids and e[2] in ids]
        if keep and connected:
            blob += param(4, struct.pack('<I', len(keep)) + b''.join(struct.pack('<4I', *e) for e in keep))
        if 0x419a in ids and tagged:
            blob += param(6)
        return blob

    all_indices = list(range(len(modules)))
    probes = [(1, subset(all_indices)), (2, subset(all_indices, False)), (3, subset(all_indices, False, False))]
    seen = set()
    for i, (mid, _) in enumerate(modules):
        if mid not in seen:
            probes.append((mid, subset([i])))
            seen.add(mid)
    checked(len(probes) <= 20 and all(0 < len(b) <= 3440 for _, b in probes), 'TX probe size')
    return probes


def diagnostic_tx(data):
    """Open-only fault isolation with the near-end signal connected directly.

    The missing external SMECNS dependency must not be reported as qualified.
    Preserve the far-end monitor and leave its output unconnected. The test
    never prepares, starts or transmits this route.
    """
    offset, size = struct.unpack_from('<II', data, 24)
    checked(size == 3440, 'unexpected TX layout')
    tx = data[offset:offset+size]
    group = list(params(tx[1360:2784]))
    mods, props, links = (group[i][2] for i in (2, 3, 4))
    modules = list(struct.iter_unpack('<2I', mods[16:]))
    at = modules.index((0x07001031, 0x41a0))
    checked(len(modules) == 18 and struct.unpack_from('<I', props, 4 + at*24)[0] == 0x41a0,
            'unexpected SMECNS location')
    edges = list(struct.iter_unpack('<4I', links[4:]))
    touched = [e for e in edges if 0x41a0 in (e[0], e[2])]
    checked(sorted(touched) == sorted([(0x41a1, 1, 0x41a0, 2), (0x419c, 1, 0x41a0, 4),
                                      (0x41a0, 1, 0x41a3, 2), (0x41a0, 3, 0x41a4, 2)]),
            'unexpected SMECNS ports')
    edges = [e for e in edges if e not in touched] + [(0x41a1, 1, 0x41a3, 2)]
    bodies = {2: mods[:12] + struct.pack('<I', 17) + mods[16:16+at*8] + mods[24+at*8:],
              3: struct.pack('<I', 17) + props[4:4+at*24] + props[28+at*24:],
              4: struct.pack('<I', len(edges)) + b''.join(struct.pack('<4I', *e) for e in edges)}
    out = tx[:1360]
    for i, (mod, pid, body) in enumerate(group):
        body = bodies.get(i, body)
        out += struct.pack('<4I', mod, pid, len(body), 0) + body + bytes(-len(body) % 8)
    out += tx[2784:]
    checked(len(out) == size-80 and len(list(params(out))) == len(list(params(tx))), 'TX control shape')
    return out


def header(source, output, alternates=None):
    data = source.read_bytes()
    checked(len(data) == 65536 and hashlib.sha256(data).hexdigest() == PACK_SHA, 'unexpected handset graph')
    with output.open('w') as stream:
        if alternates:
            for name in ('dual', 'rve'):
                raw = (Path(alternates) / (name + '.pack')).read_bytes()
                _, size, sha = ROUTES[name]
                checked(len(raw) == size and hashlib.sha256(raw).hexdigest() == sha,
                        'unexpected ' + name + ' handset graph')
                stream.write(f'alignas(64) static const uint8_t vg{name.title()}[{size}] = {{\n')
                for at in range(0, len(raw), 32):
                    stream.write(','.join(map(str, raw[at:at + 32])) + ',\n')
                stream.write('};\n')
            stream.write('#define MARBLE_VOICE_ALTERNATES 1\n')
        stream.write('alignas(64) static const uint8_t vgData[65536] = {\n')
        for at in range(0, len(data), 32):
            stream.write(','.join(map(str, data[at:at + 32])) + ',\n')
        stream.write('};\n')
        probes = processing_probes(data)
        control = diagnostic_tx(data)
        stream.write('alignas(8) static const uint8_t vgDiagnosticTx[] = {\n')
        for at in range(0, len(control), 32):
            stream.write(','.join(map(str, control[at:at + 32])) + ',\n')
        stream.write('};\n')
        for i, (_, blob) in enumerate(probes):
            stream.write(f'alignas(8) static const uint8_t vgPart{i}[] = {{\n')
            for at in range(0, len(blob), 32):
                stream.write(','.join(map(str, blob[at:at + 32])) + ',\n')
            stream.write('};\n')
        stream.write('static const struct VgPart { unsigned mid, size; const uint8_t *data; } vgParts[] = {\n')
        for i, (mid, blob) in enumerate(probes):
            stream.write(f'{{{mid}, {len(blob)}, vgPart{i}}},\n')
        stream.write('};\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor', type=Path)
    parser.add_argument('graphservices', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--route', choices=ROUTES, default='single')
    args = parser.parse_args()
    build(args.vendor.resolve(), args.graphservices.resolve(), args.output, args.route)
