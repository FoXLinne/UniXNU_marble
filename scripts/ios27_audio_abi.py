import bisect
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKSPACE = ROOT.parents[1]
DEFAULT_TREE = WORKSPACE / 'outputs/UniXNU_marble/ios27_24B119/tree'
DEFAULT_KERNELCACHE = (WORKSPACE / 'outputs/UniXNU_marble/ios27_24B119/ipsw/24B119'
                       / 'kernelcache.decompressed')
RECORDS = ROOT / 'records/ios27-24B119'
BASE_SLOTS = 168  # IOService virtual entries in 24B119 (verified derivation)


def fail(message):
    raise SystemExit(message)


def require(value, message):
    if not value:
        fail(message)


# ---------------------------------------------------------------------------
# XnuPrelink import (vendored in the staged tree / component sources).
# ---------------------------------------------------------------------------

_kc = None
_np = None


def import_xnuprelink(tree=None):
    global _kc, _np
    if _kc is not None:
        return _kc, _np
    bases = []
    if tree:
        bases += [Path(tree) / 'kits/XnuPrelink', Path(tree) / 'drivers/XnuPrelink']
    bases += [ROOT / 'ios27/sources/XnuPrelink', ROOT / 'ios18/sources/XnuPrelink']
    for base in bases:
        if (base / 'kc_image.py').exists():
            sys.path.insert(0, str(base))
            break
    else:
        fail('XnuPrelink kit (kc_image.py) not found; pass --tree with the kit staged')
    import kc_image
    import native_prelink
    _kc, _np = kc_image, native_prelink
    return _kc, _np

def _s(value, bits):
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


def bitmask_imm(n_bit, imms, immr, width):
    """ARM bitmask-immediate decode for mov/orr #imm aliases."""
    length = 31 - (imms | (n_bit << 6)).bit_length() + 1 if (imms | (n_bit << 6)) else 0
    # Standard algorithm: find the highest set bit of (N:~imms).
    combined = (n_bit << 6) | (~imms & 0x3f)
    length = combined.bit_length() - 1
    require(0 < length < 7, f'invalid bitmask immediate N={n_bit} imms={imms:#x}')
    esize = 1 << length
    require(esize <= width, 'bitmask element wider than register')
    levels = esize - 1
    s_val = imms & levels
    r_val = immr & levels
    require(s_val != levels, 'reserved bitmask immediate')
    welem = (1 << (s_val + 1)) - 1
    welem &= (1 << esize) - 1
    welem = ((welem >> r_val) | (welem << (esize - r_val))) & ((1 << esize) - 1)
    out = 0
    for base in range(0, width, esize):
        out |= welem << base
    return out & ((1 << width) - 1)


def decode_function(member, va, max_instructions=200):
    """Straight-line facts for the function at va inside a member image.

    Returns {'adds': {reg: target}, 'loads': {reg: addr}, 'movs': {reg: imm},
             'calls': [(pc,target)], 'stores': [(pc,target)], 'refs': [target]}.
    Only the last write to each register survives; unknown instructions drop
    page provenance like kc_image.scan.
    """
    code = member.read(va, max_instructions * 4)
    pages, adds, loads, movs, calls, stores, refs = {}, {}, {}, {}, [], [], []
    call_args = []

    def arg(reg):
        if reg in adds:
            return adds[reg]
        if reg in loads:
            return loads[reg]
        return movs.get(reg)

    for i in range(len(code) // 4):
        word, = struct.unpack_from('<I', code, 4 * i)
        pc = va + 4 * i
        if word & 0x9f000000 == 0x90000000:  # adrp
            imm = _s(((word >> 5) & 0x7ffff) << 2 | ((word >> 29) & 3), 21)
            pages[word & 31] = (pc & ~0xfff) + (imm << 12)
            continue
        base = (word >> 5) & 31
        if word & 0xff800000 == 0x91000000 and base in pages:  # add imm
            target = pages[base] + (((word >> 10) & 0xfff) << (12 if word & 0x400000 else 0))
            adds[word & 31] = target
            refs.append(target)
            pages.pop(base, None)
            continue
        if word & 0x3b000000 == 0x39000000 and base in pages:  # ldr/str uoff
            size = 4 if word & 0x04800000 == 0x04800000 else word >> 30
            target = pages[base] + (((word >> 10) & 0xfff) << size)
            if word & 0x00400000 == 0:
                stores.append((pc, target))
            else:
                loads[word & 31] = target
                refs.append(target)
            pages.pop(base, None)
            continue
        if word & 0x7f800000 in (0x52800000, 0xd2800000):  # movz 32/64
            reg = word & 31
            movs[reg] = ((word >> 5) & 0xffff) << (((word >> 21) & 3) * 16)
            continue
        if word & 0x7f800000 in (0x72800000, 0xf2800000):  # movk 32/64
            reg = word & 31
            shift = ((word >> 21) & 3) * 16
            movs[reg] = (movs.get(reg, 0) & ~(0xffff << shift)) \
                | (((word >> 5) & 0xffff) << shift)
            continue
        if word & 0x7f800000 in (0x32000000, 0xb2000000):  # orr #imm (mov alias)
            reg = word & 31
            try:
                movs[reg] = bitmask_imm((word >> 22) & 1, (word >> 10) & 0x3f,
                                        (word >> 16) & 0x3f,
                                        64 if word & 0x80000000 else 32)
            except SystemExit:
                movs.pop(reg, None)
            continue
        if word & 0x7c000000 == 0x14000000:
            if word >> 31:
                target = pc + _s(word & 0x3ffffff, 26) * 4
                calls.append((pc, target))
                call_args.append((target, {r: arg(r) for r in range(8)}))
            continue
        if word & 0xfffffc1f == 0xd65f0000:
            break
        if word >> 12 == 0xd5032 or word >> 16 == 0xd503:
            continue  # hint/nop/pac/bti: no register effect
        # mov rd, rm (orr register): carry the source register's value.
        if word & 0xffe0fc00 in (0xaa0003e0, 0x2a0003e0):
            src = (word >> 16) & 31
            val = arg(src)
            reg = word & 31
            if val is not None:
                movs[reg] = val
            else:
                movs.pop(reg, None)
            continue
        if word & 0xff800000 == 0x91000000 or word & 0x3b000000 == 0x39000000:
            continue  # add/ldr/str with an unknown base: value is opaque, keep movs
        pages.clear()
        movs.clear()
    return {'adds': adds, 'loads': loads, 'movs': movs, 'calls': calls,
            'call_args': call_args, 'stores': stores, 'refs': refs}


# ---------------------------------------------------------------------------
# Kernel collection access.
# ---------------------------------------------------------------------------


class Collection:
    def __init__(self, path):
        kc, _ = import_xnuprelink()
        self.path = Path(path)
        self.data = self.path.read_bytes()
        self.image = kc.Image(self.data)
        self.members = {}
        for name, (_, fileoff) in self.image.entries.items():
            if name.endswith('.symbolicated'):
                continue
            self.members[name] = kc.Image(self.data, fileoff)
        self.sha256 = hashlib.sha256(self.data).hexdigest()

    def member(self, bundle):
        return self.members.get(bundle)

    def exec_ranges(self, member):
        return [(s['va'], s['va'] + s['size']) for s in member.segments
                if s['name'] in ('__TEXT_EXEC', '__TEXT') and s['size']]

    def function_starts(self, member):
        return member.function_starts()

    def containing_function(self, member, va):
        starts = self.function_starts(member)
        i = bisect.bisect_right(starts, va) - 1
        return starts[i] if i >= 0 else None

    def find_cstring(self, member, text):
        needle = text.encode() + b'\0'
        hits = []
        for segment in member.segments:
            blob = self.data[segment['fileoff']:segment['fileoff'] + segment['filesize']]
            at = blob.find(needle)
            while at != -1:
                if at == 0 or not (65 <= blob[at - 1] <= 90 or 97 <= blob[at - 1] <= 122
                                   or 48 <= blob[at - 1] <= 57 or blob[at - 1] == 95):
                    hits.append(segment['va'] + at)
                at = blob.find(needle, at + 1)
        return hits

    def functions_referencing(self, member, targets):
        """Function starts in member whose code references any target VA."""
        targets = set(targets)
        found = []
        for lo, hi in self.exec_ranges(member):
            try:
                code = member.read(lo, hi - lo)
            except ValueError:
                # Trim an unbacked tail (e.g. __TEXT padding in the kernel).
                try:
                    end = min(hi, max((s['va'] + s['filesize'] for s in member.segments
                                       if s['va'] < hi and s['filesize']),
                                      default=lo))
                    code = member.read(lo, end - lo) if end > lo else b''
                except ValueError:
                    continue
                if not code:
                    continue
            starts = member.function_starts()
            # Scan raw code for adrp+add/ldr refs to targets, then attribute
            # to the containing function start.
            pages = {}
            for off in range(0, len(code) - 3, 4):
                word, = struct.unpack_from('<I', code, off)
                pc = lo + off
                if word & 0x9f000000 == 0x90000000:
                    imm = _s(((word >> 5) & 0x7ffff) << 2 | ((word >> 29) & 3), 21)
                    pages[word & 31] = (pc & ~0xfff) + (imm << 12)
                    continue
                base = (word >> 5) & 31
                hit = None
                if word & 0xff800000 == 0x91000000 and base in pages:
                    hit = pages[base] + (((word >> 10) & 0xfff) << (12 if word & 0x400000 else 0))
                    pages.pop(word & 31, None)
                elif word & 0x3b000000 == 0x39000000 and base in pages:
                    size = 4 if word & 0x04800000 == 0x04800000 else word >> 30
                    hit = pages[base] + (((word >> 10) & 0xfff) << size)
                    pages.pop(word & 31, None)
                else:
                    pages.clear()
                    continue
                if hit in targets:
                    i = bisect.bisect_right(starts, pc) - 1
                    if i >= 0 and starts[i] not in found:
                        found.append(starts[i])
        return found


def fixups(collection):
    """Chained fixups live on the collection image, not per-member."""
    try:
        return collection.image.fixups()
    except (ValueError, struct.error):
        return {}


def vtable_entries(collection, address_point):
    """Per-entry {target, auth, key, diversity, address_diversity} from chained
    fixups starting at the address point (vtable + 0x10)."""
    fx = fixups(collection)
    entries = []
    site = address_point
    while site in fx:
        target, auth, key, div, adiv = fx[site]
        if not auth:
            break
        entries.append({'target': target, 'auth': auth, 'key': key,
                        'diversity': div, 'address_diversity': adiv})
        site += 8
    return entries


# ---------------------------------------------------------------------------
# Original-class derivation (verified recipe):
#  - functions referencing the class-name cstring
#  - the metaclass constructor loads gMetaClass (adrp+add) as x0, the cstring
#    as x1, the size in w3, calls OSMetaClass::OSMetaClass
#  - getMetaClass returns gMetaClass with no calls
#  - instance constructors store the signed vtable address point (a fixup site)
# ---------------------------------------------------------------------------


def _exec_set(collection, member):
    out = set()
    for lo, hi in collection.exec_ranges(member):
        out.add(lo)
        out.add(hi)
    return out


def _in_exec(collection, member, va):
    for lo, hi in collection.exec_ranges(member):
        if lo <= va < hi:
            return True
    return False


def _writable_data(collection, member, va):
    for s in member.segments:
        if s['va'] <= va < s['va'] + s['size'] and s['name'] not in (
                '__TEXT', '__TEXT_EXEC', '__DATA_CONST', '__LINKEDIT'):
            return True
    return False


def derive_class(collection, bundle, classname):
    member = collection.member(bundle)
    require(member is not None, f'{classname}: fileset {bundle} absent from collection')
    cstrings = collection.find_cstring(member, classname)
    require(cstrings, f'{classname}: class-name cstring not found in {bundle}')
    refs = collection.functions_referencing(member, cstrings)
    require(refs, f'{classname}: no code references the class-name cstring')
    facts = {start: decode_function(member, start) for start in refs}
    fix = fixups(collection)

    # Instance vtable candidates: address points (ref or ref+0x10) that are
    # auth fixup sites chaining >= BASE_SLOTS entries. A neighbouring class
    # shares the cstring family, so each candidate must prove itself.
    candidates = {}
    for start, fn in facts.items():
        for t in fn['refs']:
            for ap in (t, t + 0x10):
                if ap in fix and fix[ap][1]:
                    n = 0
                    while ap + 8 * n in fix and fix[ap + 8 * n][1]:
                        n += 1
                    if n:
                        candidates[ap - 0x10] = n
    big = {v: n for v, n in candidates.items() if n >= BASE_SLOTS}
    require(big, f'{classname}: no vtable with >= {BASE_SLOTS} entries among cstring refs')

    # Candidate identity comes from slot 7: the getMetaClass function returns
    # the actual gMetaClass. The metaclass is then proven by a registration
    # call in the cstring family naming this classname with a real size.
    proven = []
    for vt in sorted(big, key=big.get, reverse=True):
        ap = vt + 0x10
        entries = vtable_entries(collection, ap)
        getter = entries[7]['target'] if len(entries) > 7 else None
        meta_address = None
        if getter:
            gfn = decode_function(member, getter, 32)
            data_refs = [t for t in gfn['refs']
                         if _writable_data(collection, member, t)]
            if gfn['adds'].get(0) and _writable_data(
                    collection, member, gfn['adds'][0]):
                meta_address = gfn['adds'][0]
            elif data_refs:
                meta_address = data_refs[0]
        # Registration proof levels for this candidate's metaclass:
        #   3: a call presets x0 = metaclass, x1 = classname, w3 = size
        #   2: a call passes x1 = classname, w3 = size in a function that
        #      also references the metaclass
        #   1: the metaclass is referenced by the cstring family at all
        #   0: reject — the metaclass belongs to a neighbouring class
        meta_ctor, size, proof = None, None, 0
        for start, fn in facts.items():
            for _, args in fn['call_args']:
                if args.get(1) in cstrings and (args.get(3) or 0) > 0x20:
                    if args.get(0) == meta_address:
                        meta_ctor, size, proof = start, args[3], 3
                    elif proof < 3 and meta_address in fn['refs']:
                        meta_ctor, size, proof = start, args[3], 2
                    elif proof == 0:
                        size = args[3]
            if meta_address is not None and meta_address in fn['refs']:
                proof = max(proof, 1)
        if meta_address is None or proof == 0:
            continue
        proven.append({'vtable': vt, 'entries': entries,
                       'metaclass': meta_address, 'meta_ctor': meta_ctor,
                       'instance_size': size, 'get_meta_class': getter,
                       'proof': proof})
    require(proven, f'{classname}: every vtable candidate was rejected as ambiguous')
    best_proof = max(p['proof'] for p in proven)
    best_set = [p for p in proven if p['proof'] == best_proof]
    require(len(best_set) == 1,
            f'{classname}: {len(best_set)} equally-proven candidates '
            f'(metaclasses {[hex(p["metaclass"]) for p in best_set]})')
    best = best_set[0]
    require(best['metaclass'] is not None,
            f'{classname}: slot-7 getter resolves no metaclass; ABI pending')
    require(best['instance_size'],
            f'{classname}: no registration call proves the instance size')
    vtable, entries = best['vtable'], best['entries']
    meta_address = best['metaclass']

    # Instance constructors: functions in the metaclass object's pointer
    # window whose code references the vtable address point.
    ap = vtable + 0x10
    ctors = []
    for off in range(0, 0x200, 8):
        site = meta_address + off
        if site in fix and fix[site][1]:
            target = fix[site][0]
            if _in_exec(collection, member, target):
                fn = decode_function(member, target, 64)
                if ap in fn['refs'] or vtable in fn['refs']:
                    ctors.append(target)
    reviewed = RECORDS / 'constructor-bindings.json'
    if reviewed.is_file():
        review = json.loads(reviewed.read_text())
        record = review.get('classes', {}).get(classname)
        if record:
            require(review['kernelcache_sha256'] == collection.sha256,
                    f'{classname}: constructor collection identity changed')
            require(record['status'] == 'verified' and record['bundle'] == bundle
                    and int(record['vtable'], 0) == vtable
                    and record['instance_size'] == best['instance_size'],
                    f'{classname}: constructor class identity changed')
            address = int(record['address'], 0)
            body = bytes.fromhex(record['bytes'])
            require(address in member.function_starts()
                    and member.read(address, len(body)) == body
                    and hashlib.sha256(body).hexdigest() == record['sha256'],
                    f'{classname}: reviewed constructor instructions changed')
            ctors = [address]
    return {'class': classname, 'bundle': bundle, 'vtable': vtable,
            'slots': len(entries), 'entries': entries,
            'metaclass': meta_address, 'metaclass_ctor': best['meta_ctor'],
            'instance_size': best['instance_size'],
            'get_meta_class': best['get_meta_class'],
            'constructors': ctors,
            'destructors': [entries[i]['target'] for i in (0, 1)]}

def is_data_symbol(symbol):
    """Mach-O symbols bound as absolute values, not branch stubs: vtables,
    typeinfo and gMetaClass objects are data; methods are code."""
    return symbol.startswith(('__ZTV', '__ZTI', '__ZTS', '__ZTT')) \
        or symbol.endswith('gMetaClassE')


def emit_bindings(bindings, out_dir, name='original-bindings'):
    data_lines, code_lines = [], []
    for symbol, va in sorted(bindings.items()):
        if is_data_symbol(symbol):
            data_lines.append(f'.globl {symbol}\n.set {symbol}, {va:#x}')
        else:
            code_lines += [
                f'\t.globl {symbol}', '\t.p2align 2', f'{symbol}:',
                '\thint #34',  # bti c: land here for indirect original calls
                f'\tmovz x16, #0x{va & 0xffff:x}',
                f'\tmovk x16, #0x{(va >> 16) & 0xffff:x}, lsl #16',
                f'\tmovk x16, #0x{(va >> 32) & 0xffff:x}, lsl #32',
                f'\tmovk x16, #0x{(va >> 48) & 0xffff:x}, lsl #48',
                '\tbr x16']
    emitted = []
    if data_lines:
        p = out_dir / f'{name}-data.S'
        p.write_text('\n'.join(data_lines) + '\n')
        emitted.append(p)
    if code_lines:
        p = out_dir / f'{name}-code.S'
        p.write_text('\n'.join(code_lines) + '\n')
        emitted.append(p)
    return emitted


def assemble(source, obj):
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'],
                                  text=True).strip()
    subprocess.check_call(['xcrun', 'clang', '-target', 'arm64e-apple-ios27.2',
                           '-isysroot', sdk, '-c', str(source), '-o', str(obj)])
