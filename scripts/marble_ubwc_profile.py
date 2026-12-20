#!/usr/bin/env python3
"""Cross-check the stock Marble SDE catalog and DTS. No device access."""
import argparse
import hashlib
import json
import re
import struct
import subprocess
from pathlib import Path

DIGEST = '07837361ce33fec38fb2d65481cf2f1b7f3364af0a13066a11237508b8d9fad7'
PROPS = {9:'highest-bank-bit', 10:'ubwc-version', 11:'ubwc-static',
         12:'ubwc-swizzle', 25:'macrotile-mode'}


def module_check(module):
    data = module.read_bytes()
    if hashlib.sha256(data).hexdigest() != DIGEST:
        raise ValueError('unknown msm_drm.ko')
    symbols = subprocess.check_output(['llvm-nm', '-S', module], text=True)
    for offset, name in [(0x31c8, 'sde_prop'), (0xdefd0, 'sde_top_parse_dt'),
                         (0xf19e4, 'sde_hw_reset_ubwc')]:
        if not re.search(rf'^0*{offset:x} [0-9a-f]+ [dtT] {name}$', symbols, re.M):
            raise ValueError('missing symbol ' + name)
    rel = subprocess.check_output(['llvm-readelf', '-r', module], text=True)
    ro = data[0x197d78:0x197d78+0x8b4b0]
    for index, prop in PROPS.items():
        at = 0x31c8+index*24+8
        off = ro.index(('qcom,sde-'+prop+'\0').encode())
        if not re.search(rf'^0*{at:x} +\w+ R_AARCH64_ABS64 +0+ \.rodata \+ {off:x}$', rel, re.M):
            raise ValueError('catalog mismatch ' + prop)
    for off, name in [(0x12895, '/memory'), (0x1289d, 'ddr_device_type'),
                      (0x51ac7, 'UBWC_STATIC'), (0x4c07, 'UBWC_CTRL_2'),
                      (0x1d72, 'UBWC_PREDICTION_MODE')]:
        if ro[off:off+len(name)+1] != name.encode()+b'\0':
            raise ValueError('unexpected register or memory name')
    # .text file offset 0x1000. Verify the pair stride and the catalog slot
    # written by sde_top_parse_dt and then consumed by sde_hw_reset_ubwc.
    for pc, word in [(0xdf2cc, 0x9100235a), (0xdf2c0, 0xb9097288),
                     (0xf1abc, 0xb949726c)]:
        if struct.unpack_from('<I', data, 0x1000+pc)[0] != word:
            raise ValueError('catalog instruction mismatch at '+hex(pc))


def profile(text):
    def cells(key):
        matches = re.findall(r'^\s*'+re.escape(key)+r'\s*=\s*<([^>]+)>;', text, re.M)
        if len(matches) != 1:
            raise ValueError('missing or duplicate ' + key)
        return [int(s, 0) for s in matches[0].split()]
    if 'qcom,ukee' not in text or 'SM7475' not in text:
        raise ValueError('wrong board')
    ddr, = cells('ddr_device_type')
    pairs = cells('qcom,sde-highest-bank-bit')
    if not ddr or len(pairs)%2 or not 2 <= len(pairs) <= 128:
        raise ValueError('malformed DDR selection')
    # Stock also permits a wildcard and defaults to 2. Require explicit,
    # unambiguous evidence instead of relying on a fallback.
    matches = [v for k,v in zip(pairs[::2], pairs[1::2]) if k in (ddr,0)]
    if len(matches)!=1 or 0 in pairs[::2] or matches[0] not in (1,2,3):
        raise ValueError('unproven bank selection')
    def scalar(index):
        value, = cells('qcom,sde-'+PROPS[index])
        return value
    version, spread, swizzle, macro = map(scalar, (10,11,12,25))
    if version!=0x400 or spread not in (0,1) or swizzle not in range(8) or macro not in (0,1):
        raise ValueError('unexpected SDE profile')
    bank = matches[0]
    value = swizzle | (spread<<3) | (bank<<4) | (macro<<12)
    return dict(ddr_type=ddr, bank_code=bank, highest_bank_bit=13+bank,
                sde_version=hex(version), static_if_v4=hex(value),
                stock_ctrl2_by_decoder={'0x4000':2,'0x4003':3},
                stock_prediction_if_v4=1, decoder_measured=False,
                producer_verified=False, scanout_enabled=False)


if __name__ == '__main__':
    cmd = argparse.ArgumentParser(description=__doc__)
    cmd.add_argument('module', type=Path)
    cmd.add_argument('dts', nargs='+', type=Path)
    args = cmd.parse_args()
    module_check(args.module)
    profiles = [profile(p.read_text()) for p in args.dts]
    if any(item!=profiles[0] for item in profiles):
        raise ValueError('conflicting device trees')
    print(json.dumps(dict(module_sha256=DIGEST, trees=len(profiles), **profiles[0]), indent=2))
