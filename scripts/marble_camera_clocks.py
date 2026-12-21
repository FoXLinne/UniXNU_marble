#!/usr/bin/env python3
"""Cross-check marble camera clock branches and source tables offline."""
import argparse
import hashlib
import json
import re
import struct
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

DIGEST = '92354f4492df349f179f580da93ac897e340173ffe48bd2d7ea826d86a1525a7'


def inspect(module):
    if hashlib.sha256(module.read_bytes()).hexdigest() != DIGEST:
        raise ValueError('unknown camcc module')
    nm = subprocess.check_output(['llvm-nm', '-S', module], text=True)
    names = {name:(int(at,16),int(size,16)) for at,size,name in
             re.findall(r'^([0-9a-f]+) ([0-9a-f]+) [dr] (\w+)$', nm, re.M)}
    rel = subprocess.check_output(['llvm-readelf', '-r', module], text=True)
    ro_refs = {int(at,16):int(off,16) for at,off in
               re.findall(r'^([0-9a-f]+) +\w+ R_AARCH64_ABS64 +0+ \.rodata \+ ([0-9a-f]+)$', rel, re.M)}
    with TemporaryDirectory() as td:
        d, r = Path(td)/'data', Path(td)/'rodata'
        subprocess.run(['llvm-objcopy', '--dump-section', '.data='+str(d),
                        '--dump-section', '.rodata='+str(r), module, Path(td)/'copy'], check=True)
        data, ro = d.read_bytes(), r.read_bytes()
    branches = {}
    for name in ('mclk0','csi1phytimer','csiphy1','ife_lite_ahb',
                 'ife_lite','ife_lite_cphy_rx','ife_lite_csid','cpas_ife_lite',
                 'core_ahb','cpas_ahb','cpas_fast_ahb','camnoc_axi','camnoc_dcd_xo',
                 'bps_ahb','bps_fast_ahb','icp_ahb','ife_0_fast_ahb','ife_1_fast_ahb',
                 'ife_2_fast_ahb','ipe_nps_ahb','ipe_nps_fast_ahb','ipe_pps_fast_ahb',
                 'sbi_ahb','sfe_0_fast_ahb','sfe_1_fast_ahb'):
        at,size = names['cam_cc_'+name+'_clk']
        halt, = struct.unpack_from('<I', data, at+4)
        gate,mask = struct.unpack_from('<2I', data, at+72)
        if size != 168 or halt != gate or mask != 1 or gate >= 0x20000 or gate%4:
            raise ValueError('unexpected branch '+name)
        branches[name] = hex(gate)
    sources = {}
    required = dict(cphy_rx=400000000,csi1phytimer=400000000,ife_lite=400000000,
                    ife_lite_csid=400000000,slow_ahb=80000000,fast_ahb=100000000,
                    camnoc_axi=300000000)
    for name,target in required.items():
        at,size = names['cam_cc_'+name+'_clk_src']
        cmd, = struct.unpack_from('<I', data, at)
        parent, table = ro_refs[at+8], ro_refs[at+16]
        if size != 184 or cmd >= 0x20000 or cmd%4 or parent != names['cam_cc_parent_map_0'][0]:
            raise ValueError('unexpected source '+name)
        pairs = dict(struct.iter_unpack('<BB',ro[parent:parent+names['cam_cc_parent_map_0'][1]]))
        table_size, = [s for k,(off,s) in names.items() if k.startswith('ftbl_') and off==table]
        rates = []
        for rate,src,hid in struct.iter_unpack('<QBB14x', ro[table:table+table_size]):
            if not rate:
                break
            rates.append(dict(hz=rate,parent_index=src,mux=pairs[src],hid=hid))
        matches = [row for row in rates if row['hz']==target]
        if len(matches)!=1:
            raise ValueError('missing or ambiguous low-SVS rate '+name)
        cfg = (matches[0]['mux'] << 8) | matches[0]['hid']
        sources[name] = dict(command=hex(cmd),rates=rates,low_svs_cfg=hex(cfg))
    if branches['mclk0']!='0x15018' or sources['csi1phytimer']['command']!='0x15104':
        raise ValueError('wrong CAMCC layout')
    return dict(sha256=DIGEST,camcc_base='0xade0000',branches=branches,sources=sources,
                parent_lock_verified=False,hardware_programmed=False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('module', type=Path)
    print(json.dumps(inspect(parser.parse_args().module),indent=2))
