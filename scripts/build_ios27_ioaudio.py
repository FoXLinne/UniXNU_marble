"""Bind the board input driver to the stock 24B119 IOAudio2Family."""
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys

from marble_xigua import VENDOR, verify_import

BUNDLE = 'com.apple.iokit.IOAudio2Family'
STOCK_SHA256 = '8cc8eccc429aa95397aef0ffe64b226e71b014d84190c1e3f84cf5c270a6e6bc'
SLOTS = 197
# Upstream uses private placeholder names for these inherited methods.
# No board code calls or implements them. Import the stock ABI for their
# references just as we import the implementation address for each slot.
OPAQUE = {173: '568', 175: '578', 176: '580', 177: '588', 178: '590', 188: '5e0'}
SUPER = {14: 'free', 86: 'start', 87: 'stop', 169: 'start_io', 170: 'stop_io', 174: 'status'}


def prepare(out):
    verify_import()
    source = (VENDOR / 'XiguaIOA2Audio.cpp').read_text()
    start = source.index('constexpr uint32_t kStreamID')
    end = source.index('OSArray *makeVolumeControlsArray', start)
    # Preserve xigua's stream dictionaries and exact ratio timebase. Only
    # the bottom microphone is in this graph. Do not advertise a front port.
    body = source[start:end]
    body = re.sub(r'^constexpr uint32_t (k\w+) = .*$', lambda m: m[0] if m[1] in {
        'kStreamID', 'kDataSourceControlID', 'kClockDomain', 'kTransportBuiltIn',
        'kFormatLPCM', 'kFormatFlagsSignedIntPacked', 'kTerminalMicrophone',
        'kPortMicBottom', 'kClassSelector', 'kClassDataSource', 'kScopeInput',
        'kScopeGlobal', 'kSelectorIMic', 'kPropPortType', 'kCustomDataRaw'} else '', body, flags=re.M)
    (out / 'MarbleIOAudioHelpers.inc').write_text(source.splitlines()[0] + '\n' + body)


def stock(collection, derive):
    if collection.sha256 != STOCK_SHA256:
        raise ValueError('Unknown IOAudio2Family input')
    cls = derive(collection, BUNDLE, 'IOAudio2Device')
    member = collection.member(BUNDLE)
    if (cls['vtable'], cls['metaclass'], cls['slots'], cls['instance_size']) != (
            0xfffffff007fe4c60, 0xfffffff00afaa140, SLOTS, 0xe8):
        raise ValueError('Unexpected IOAudio2Device registration')
    entries = cls['entries']
    for e in entries:
        if (e['auth'], e['key'], e['address_diversity']) != (1, 0, 1):
            raise ValueError('Invalid audio vtable signing')
    starts = set(member.function_starts())
    for target in (0xfffffff0098f50f0, 0xfffffff0098f5160, *(entries[i]['target'] for i in SUPER)):
        if target not in starts:
            raise ValueError('Unverified audio function start')
    if 0xfffffff0098f50f0 not in collection.functions_referencing(member,[cls['vtable']+16,cls['vtable']]):
        raise ValueError('Unverified audio constructor')
    return [(e['target'],e['diversity']) for e in entries]


def compile_driver(command, cwd, stock_slots, obj):
    asm = obj.with_suffix('.s')
    args = [arg for arg in command if arg != '-c']
    args[args.index('-o') + 1] = str(asm)
    args += ['-S', '-Oz']
    subprocess.check_output(args, cwd=cwd, stderr=subprocess.STDOUT)
    text = asm.read_text()
    for index, suffix in OPAQUE.items():
        pattern = r'(__ZN14IOAudio2Device12_ioa2Slot' + suffix + r'E\w+@AUTH\(ia,)\d+(,addr\))'
        text, count = re.subn(pattern, lambda m: m[1] + str(stock_slots[index][1]) + m[2], text)
        if count != 1:
            raise ValueError(f'Unexpected imported IOAudio2Device slot {index}')
    asm.write_text(text)
    subprocess.check_output(['xcrun','--sdk','iphoneos','clang','--target=arm64e-apple-ios27.2','-mkernel','-c',asm,'-o',obj],
                            cwd=cwd, stderr=subprocess.STDOUT)


def bindings(output, obj, slots):
    symbols, entries = object_entries(obj)
    table, = [value for name, value, _ in symbols if name == '__ZTV17MarbleCodecDevice']
    functions = {'__ZN14IOAudio2DeviceC2EPK11OSMetaClass': 0xfffffff0098f50f0,
                 '__ZN14IOAudio2DeviceD2Ev': 0xfffffff0098f5160}
    data = {'__ZTV14IOAudio2Device': 0xfffffff007fe4c60, '__ZN14IOAudio2Device10gMetaClassE': 0xfffffff00afaa140}
    for i, (target, diversity) in enumerate(slots):
        name, word = entries[table + 16 + i * 8]
        if (word >> 32 & 0xffff) != diversity or (word >> 48 & 7) != 1 or not word >> 63:
            raise ValueError(f'24B119 IOAudio2Device ABI differs at slot {i} ({name})')
        if i in OPAQUE and not name.startswith('__ZN14IOAudio2Device12_ioa2Slot' + OPAQUE[i] + 'E'):
            raise ValueError(f'Expected an inherited method at {i}')
        if i == 140 and '14IOAudio2Device13newUserClient' not in name:
            raise ValueError('The recording driver must inherit the original audio user client')
        if '14IOAudio2Device' in name:
            functions[name] = target
        if i in SUPER:
            functions['_marble_ioa2_super_' + SUPER[i]] = target
    if table + 16 + SLOTS * 8 in entries:
        raise ValueError('Unexpected extension of IOAudio2Device')
    required = {name for name, _, kind in symbols if kind == 1 and
                ('14IOAudio2Device' in name or name.startswith('_marble_ioa2_super_'))}
    missing = required - functions.keys() - data.keys()
    if missing:
        raise ValueError(f'Unbound IOAudio2Device functions {missing}')
    report = dict(family=BUNDLE, slots=SLOTS, stock=STOCK_SHA256, opaque=list(OPAQUE), bindings=functions)
    (output / 'ioa2-abi.json').write_text(json.dumps(report, indent=2) + '\n')
    return functions, {name: value for name, value in data.items() if name in required}


def object_entries(obj):
    raw = obj.read_bytes()
    sections, symbols, position = [], [], 32
    for _ in range(struct.unpack_from('<I', raw, 16)[0]):
        command, length = struct.unpack_from('<II', raw, position)
        if command == 0x19:
            for index in range(struct.unpack_from('<I', raw, position + 64)[0]):
                section = position + 72 + index * 80
                va, size, fileoff = struct.unpack_from('<QQI', raw, section + 32)
                reloc, count = struct.unpack_from('<II', raw, section + 56)
                sections.append((va, size, fileoff, reloc, count))
        elif command == 2:
            symoff, count, stroff, _ = struct.unpack_from('<4I', raw, position + 8)
            for index in range(count):
                string, kind, _, _, value = struct.unpack_from('<IBBHQ', raw, symoff + index * 16)
                symbols.append((raw[stroff + string:raw.index(b'\0', stroff + string)].decode(), value, kind))
        position += length
    entries = {}
    for va, size, fileoff, reloc, count in sections:
        for index in range(count):
            offset, bits = struct.unpack_from('<II', raw, reloc + index * 8)
            if bits >> 27 & 1 and bits >> 28 == 11 and bits >> 25 & 3 == 3:
                word = struct.unpack_from('<Q', raw, fileoff + offset)[0]
                entries[va + offset] = (symbols[bits & 0xffffff][0], word)
    return symbols, entries
