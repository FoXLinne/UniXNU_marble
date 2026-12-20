#!/usr/bin/env python3
"""Compare the stock marble 680 Lite receiver tables with the 780 reference.

Read a local camera.ko and the complete board DTS. Output only layout evidence,
never a hardware programming sequence or an instruction to enable DMA.
"""
import argparse
import hashlib
import json
import re
import struct
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

MODULE_SHA = 'c07fdf541dffdec84929772ed3c8fa69be670626a2da2f56523a80d2f79679e9'


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check_address_mode(text, code, ro, rel):
    parent = text.split('qcom,cam_smmu {',1)
    require(len(parent)==2 and 'msm_cam_smmu_ife {' in parent[1], 'missing camera SMMU')
    props = parent[1].split('msm_cam_smmu_ife {',1)[0]
    require('qcom,msm-cam-smmu' in props and 'expanded_memory' not in props,
            'unknown or expanded camera address space')
    require(ro[0x1b12c:].split(b'\0',1)[0]==b'expanded_memory','property name')
    # A pinned camera.ko tests the property and writes a byte at +0x92+2.
    # Check both the direct MMIO and common command-buffer paths.
    refs = {int(m[1],16):(m[2],int(m[3],16)) for m in re.finditer(
        r'^([a-f0-9]+) +\w+ R_AARCH64_\w+ +\w+ (\S+) \+ ([a-f0-9]+)$',rel,re.M)}
    base,offset = refs[0x3b0c4]
    require(base.startswith('iommu_cb_set.') and offset==0x92 and
            refs[0x3b0f4]==('.rodata',0x1b12c) and refs[0x3b0fc]==('of_find_property',0)
            and refs[0x9c2f4]==('cam_io_w_mb',0),'property lookup or MMIO call')
    for pos in (0x3328c,0x9c24c,0x9d490):
        require(refs[pos]==(base,offset+2),'different address flag')
    checks = {0x3b108:0xf100001f,0x3b10c:0x1a9f07e9,0x3b110:0x39000a89,
              0x9c258:0x34000449,0x9c260:0xd348ff57,0x9c2e4:0x2a1a03e0,
              0x9c2ec:0xb9400529,0x9d4a0:0x34000449,0x9d4a8:0xd348fce9,
              0x9d534:0xb9400508,0x9d53c:0xb8295947}
    for pos,op in checks.items():
        require(struct.unpack_from('<I',code,pos)[0]==op, 'address path at '+hex(pos))
    return dict(expanded_memory=False,iova_bits=32,address_shift=0,
                direct_write='0x9c2f4',queued_write='0x9d53c')


def compare(module, dts):
    require(hashlib.sha256(module.read_bytes()).hexdigest() == MODULE_SHA, 'unknown camera.ko')
    text = dts.read_text()
    for node, tag, size in (('csiphy1@ace6000', 'csiphy-v2.1.3', 0x2000),
                            ('csid-lite0@acc6000', 'csid-lite680_110', 0xa00),
                            ('ife-lite0@acc6000', 'vfe-lite680_110', 0x2800)):
        base = int(node.split('@')[1], 16)
        block = text.split('qcom,' + node + ' {', 1)[-1].split('};', 1)[0]
        require(f'"qcom,{tag}"' in block and f'reg = <{base:#x} {size:#x}>' in block
                and 'status = "ok"' in block, 'DTS layout mismatch at ' + node)
    cb = text.split('msm_cam_smmu_ife {', 1)[-1].split('iova-mem-map {', 1)[0]
    spec = re.search(r'iommus = <([^>]+)>', cb)
    require(spec is not None, 'no IFE IOMMU specifiers')
    values = [int(v, 0) for v in spec[1].split()]
    require(len(values) == 24 and values[2::3] == [0x460]*8, 'unexpected IFE stream masks')
    # All eight listed SIDs match the same masked stream set. Verify the
    # entire set, since programming eight overlapping SMRs would be invalid.
    sids = values[1::3]
    mask = values[2]
    canonical = {sid & ~mask for sid in sids}
    require(len(canonical) == 1 and canonical == {0x800} and
            len(set(sids)) == 1 << mask.bit_count(), 'unexpected IFE stream family')
    require(len(set(values[::3])) == 1, 'mixed IFE providers')
    pool = re.search(r'qcom,iommu-dma-addr-pool = <([^>]+)>', cb)
    require(pool and [int(x, 0) for x in pool[1].split()] == [0x100000, 0xffe00000],
            'unexpected IFE IOVA pool')
    nm = subprocess.check_output(['llvm-nm', '-S', module], text=True)
    symbols = {name:(int(pos, 16), int(size, 16)) for pos, size, name in
               re.findall(r'^([0-9a-f]+) ([0-9a-f]+) [dD] (\w+)$', nm, re.M)}
    with TemporaryDirectory() as td:
        data = Path(td)/'tables'
        subprocess.run(['llvm-objcopy', '--dump-section', '.data='+str(data),
                        module, Path(td)/'copy.ko'], check=True)
        raw = data.read_bytes()
        code,ro = Path(td)/'text',Path(td)/'ro'
        subprocess.run(['llvm-objcopy','--dump-section','.text='+str(code),
                        '--dump-section','.rodata='+str(ro),module,Path(td)/'copy.ko'],check=True)
        rel = subprocess.check_output(['llvm-readelf','-r',module],text=True)
        address = check_address_mode(text,code.read_bytes(),ro.read_bytes(),rel)

    def words(name):
        pos, size = symbols[name]
        require(size % 4 == 0 and pos+size <= len(raw), 'bad symbol ' + name)
        return struct.unpack_from('<%dI' % (size//4), raw, pos)

    # The stock driver dispatches on compatible, even within one board.
    # Compare active records only, excluding padding in each 50-slot block.
    phy = {}
    for i, expected in enumerate(('', '', '-m16t', '-m16t')):
        name = f'qcom,csiphy{i}@{0xace4000 + i * 0x2000:x} {{'
        require(name in text, 'missing PHY node')
        block = text.split(name, 1)[1].split('};', 1)[0]
        tag = 'qcom,csiphy-v2.1.3'+expected
        require('compatible = "' + tag + '", "qcom,csiphy";' in block, 'PHY revision')
        phy[str(i)] = tag
    generic = words('csiphy_2ph_v2_1_3_reg')
    special = words('csiphy_2ph_v2_1_3_reg_m16t')
    require(len(generic) == len(special) == 5*50*4, 'unexpected PHY table size')
    active = words('csiphy_v2_1_3')[15]
    require(active == 23, 'unexpected D-PHY lane count field')
    differences = []
    settle = []
    for lane in range(5):
        indices = range(lane*200, lane*200 + active*4, 4)
        require(all(generic[j] == special[j] and generic[j] < 0x2000 and
                    not generic[j] % 4 for j in indices), 'PHY register layout')
        differences.append(sum(generic[j:j+4] != special[j:j+4] for j in indices))
        settle.extend(hex(generic[j]) for j in indices if generic[j+3] == 2)
    require(differences == [4,3,4,4,4] and len(settle) == 5, 'PHY parameter changes')
    result = {}
    for label, a, b in [('csid_'+suffix, 'cam_ife_csid_lite_680_'+suffix+'_reg_info',
                         'cam_ife_csid_lite_780_'+suffix+'_reg_info')
                        for suffix in ('cmn', 'csi2', 'rdi_0')] + [
                            ('vfe_top', 'vfe68x_top_common_reg', 'vfe_lite78x_top_common_reg'),
                            ('vfe_bus', 'vfe680x_bus_hw_info', 'vfe_lite78x_bus_hw_info')]:
        x, y = words(a), words(b)
        require(len(x) == len(y), 'different structure sizes')
        result[label] = dict(words=len(x), differing_word_indices=[
            i for i, pair in enumerate(zip(x, y)) if pair[0] != pair[1]])
    rx = words('cam_ife_csid_lite_680_csi2_reg_info')
    rdi = words('cam_ife_csid_lite_680_rdi_0_reg_info')
    wm = words('vfe680x_bus_hw_info')
    require(rx[:6] == (0x9c,0xa0,0xa4,0xa8,0x200,0x204), 'CSI2 layout')
    require(rdi[:6] == (0xec,0xf0,0xf4,0xf8,0x500,0x504), 'RDI0 layout')
    require(wm[30:37] == tuple(range(0x1400,0x141c,4)), 'WM0 layout')
    require(wm[62] == 0x1500 and wm[94] == 0x1600, 'WM stride')
    return dict(module_sha256=MODULE_SHA, comparison=result,wm_address=address,
        ife_stream_family=dict(base='0x800', mask=hex(mask), members=len(sids),
                               iova_start='0x100000', iova_end_exclusive='0xfff00000'),
        phy_compatible=phy, phy_lane_differences=differences,
        phy_settle_offsets=settle, iommu_specifiers=[
        dict(sid=hex(sid), mask=hex(mask)) for sid, mask in zip(values[1::3],values[2::3])],
        csiphy1='0xace6000', shared_base='0xacc6000', csid_rx_cfg0=hex(rx[4]),
        csid_rdi0_cfg0=hex(rdi[4]), vfe_wm0_cfg=hex(wm[30]), vfe_wm0_addr=hex(wm[31]),
        vfe_wm_stride=hex(wm[62]-wm[30]), dma_verified=False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('module', type=Path)
    parser.add_argument('dts', type=Path)
    args = parser.parse_args()
    print(json.dumps(compare(args.module, args.dts), indent=2))
