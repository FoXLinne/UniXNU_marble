#!/usr/bin/env python3
"""Decode a GC02M1 receiver diagnostic without exposing user data."""
import argparse
import json
from pathlib import Path


def decode(d):
    if len(d) not in (48, 64, 104, 128, 160, 176) or not 1 <= d[0] <= 10:
        raise ValueError('no receiver transaction')
    stage = d[0]
    result = dict(stage=stage, drv_id=hex(d[1]), tcs_idle=d[2], tcs_control=hex(d[3]),
                  tcs_commands=d[4], tcs_irq=hex(d[5]), arc_reply=d[6:10],
                  command_status=list(map(hex, d[10:14])), command_error=d[14],
                  mxc_levels=d[24:33], mmcx_levels=d[34:40], mxc=d[15], mmcx=d[16],
                  mode=hex(d[17]), opmode=hex(d[18]), l=hex(d[19]), alpha=hex(d[20]),
                  user=hex(d[21]), restored_mode=hex(d[22]), restored_opmode=hex(d[23]),
                  stable_reads=False, pll_verified=False)
    if len(d)>=64:
        result.update(mxc_trial=d[40], saved_index=d[41], write_status=hex(d[42]),
                      acquired_indices=d[43:45], before_release=d[45], released_indices=[d[46], d[49]],
                      vote_error=d[47], release_status=hex(d[48]), root_commands=list(map(hex, d[50:54])),
                      pll_phase=d[54], last_register=hex(d[55]), last_value=hex(d[56]))
    if len(d)>=104:
        result.update(root_stage=d[57], peers=list(map(hex,d[58:64])),
                      cpas=list(map(hex,d[64:74])), phy_requests=d[74:82], phy_error=d[82],
                      roots_held=d[83], active_commands=list(map(hex,d[84:88])),
                      programmed_cfg=list(map(hex,d[88:92])), restored_cmd=list(map(hex,d[92:96])),
                      restored_cfg=list(map(hex,d[96:100])), roots_verified=False)
        branches = len(d)>=128 and bool(d[100])
        if len(d)>=128:
            result.update(branch_stage=d[100], branches_held=d[101],
                          active_gates=list(map(hex,d[102:109])),
                          restored_gates=list(map(hex,d[109:116])), branches_verified=False)
            if d[100]>4 or d[101]>7 or (d[100]==4 and d[57]!=4):
                raise ValueError('inconsistent branch stage')
        if d[57] not in range(5) or (d[57]>=2 and (d[82] or d[74:78]!=d[78:82])):
            raise ValueError('inconsistent rail readings or root stage')
        if d[57]>=2:
            # qcom-rpmh-regulator.c uses GENMASK(12,0) mV and BIT(0).
            # Preserve raw replies above. These are requests, not ADC values.
            result['phy_requests_decoded'] = [
                dict(rail=name, mv=d[i]&0x1fff, enable=d[i+1]&1)
                for name,i in (('ldob5',74),('ldoc10',76))]
        if d[57]==4:
            off=[0x80000000]*4
            if branches:
                if (d[100:102]!=[4,7] or any(v&0x80000001!=1 for v in d[102:109])
                        or any(v&0x80000001!=0x80000000 for v in d[109:116])
                        or any(v&0x80000003 for v in d[84:88])
                        or d[74:78]!=[0x80000370,0x80000001,0x800004b0,0x80000001]
                        or d[65] or d[68] or d[69]):
                    raise ValueError('invalid receiver branch trial')
                result['branches_verified']=True
            if (stage!=10 or d[83]!=4 or d[50:54]!=off or (not branches and d[84:88]!=off) or
                    d[88:92]!=[0x105,0x301,0x301,0x301] or d[92:96]!=off or any(d[96:100])
                    or any(v&0x80000001!=0x80000000 for v in d[58:64])):
                raise ValueError('clock root programming or restore mismatch')
            result['roots_verified']=True
    if len(d)>=160:
        result.update(fabric_stage=d[116],gcc_before=list(map(hex,d[117:121])),
                      fabric_peers=list(map(hex,d[121:133])),dcd_xo=hex(d[133]),
                      fabric_held=d[134:136],fabric_active=list(map(hex,d[136:143])),
                      fabric_restored=list(map(hex,d[143:150])),
                      shared_after=list(map(hex,d[150:153])),
                      gcc_after=list(map(hex,d[153:157])),fabric_verified=False)
        if d[116]>4 or d[134]>2 or d[135]>3:
            raise ValueError('invalid fabric stage')
        if d[116]==4:
            if (stage!=10 or d[134:136]!=[2,3] or
                    any(v&0x80000001!=0x80000000 for v in d[121:133])
                    or d[117:121]!=d[153:157] or 0xffffffff in d[117:121]
                    or d[64:68]!=[0x80000220,0,0x80000220,0x80000220]
                    or d[68:74]!=[0,0,0x80000000,0,0x80000000,0]
                    or d[136:140]!=[0,0x20b,0,0x203] or d[140:143]!=[0x221]*3
                    or d[143:147]!=d[70:74] or d[147:150]!=[d[64],d[66],d[67]]
                    or d[150:153]!=[d[68],d[69],d[65]]):
                raise ValueError('fabric ownership, readback or restoration mismatch')
            result['fabric_verified']=True
        if d[157]:
            status=d[157]
            if status not in (1,2,0x41584901):
                raise ValueError('unknown GCC camera AXI stage')
            complete=status==0x41584901
            if complete and (not result['fabric_verified'] or not result['branches_verified']
                             or d[117:121]!=[1,0x80000110,0x80000110,1]
                             or d[133]!=0x80000000
                             or any(v not in (0x111,0x80000111) for v in d[158:160])):
                raise ValueError('GCC camera AXI ownership or restore mismatch')
            result['gcc_axi']=dict(stage=hex(status),active=list(map(hex,d[158:160])),
                                   requests_verified=complete,
                                   both_running_observed=complete and d[158:160]==[0x111]*2)
    if len(d)==176:
        survey = []
        for start in (160,168):
            tag,ctl,id0,id1,id2,count,used,hits=d[start:start+8]
            valid=tag==0x49464501
            if valid and (not 0<count<=128 or count!=id0&255 or not 0<=hits<=used<=count
                          or ctl&1 or not ctl&1024 or id0&256 or not id2&4096
                          or id0&0x48000000!=0x48000000 or id1==0xffffffff or id2==0xffffffff):
                raise ValueError('inconsistent IFE stream survey')
            survey.append(dict(valid=valid,control=hex(ctl),ids=list(map(hex,(id0,id1,id2))),
                               slots=count,used=used,overlap=hits))
        stable=survey[0]['valid'] and survey[0]==survey[1]
        result['ife']=dict(observations=survey,stable=stable,
                           no_overlap_observed=stable and not survey[0]['overlap'],
                           route_installed=False)
    if stage < 7:
        return result
    if (d[14] or d[6:8] != d[8:10] or d[2] != 1 or d[4] or
            any(v == 0xffffffff or v & 0x10100 != 0x10100 for v in d[10:14])):
        raise ValueError('inconsistent RPMh responses')
    for k, levels in enumerate((d[24:33], d[34:40])):
        if (levels[0] or any(a >= b for a,b in zip(levels,levels[1:])) or
                not 0 <= d[6+k] < len(levels) or levels[d[6+k]] != d[15+k]):
            raise ValueError('inconsistent ARC level')
    result['stable_reads'] = True
    active_mxc=d[15]
    if len(d)>=64 and d[40]:
        if d[40] not in (3,4) or d[46] or d[49]!=1 or (d[40]==4 and stage>=8):
            raise ValueError('unrestored or incomplete MXC request')
        if d[40]==3:
            if (d[1]!=0x20700 or d[6:10]!=[0,1,0,1] or d[26]!=192 or d[35]!=64
                    or d[41] or d[43:46]!=[2,1,2] or d[47] or
                    any(v==0xffffffff or v&0x10100!=0x10100 for v in [d[42],d[48]])):
                raise ValueError('unverified MXC request or release')
            active_mxc=d[26]
            result['temporary_mxc_verified']=True
    if stage >= 8 and (active_mxc < 192 or d[16] < 48):
        raise ValueError('inadequate votes')
    if stage == 10:
        if ((len(d)>=64 and d[54]!=5) or d[17] & 0x80000105 != 0x80000005 or d[18:22] != [1, 0x4444003e, 0x8000, 0x8407]
                or d[22] & ~0x100 or d[23]):
            raise ValueError('PLL configuration, lock or rollback')
        result['pll_verified'] = True
    return result


def run(path):
    boot = json.loads((path/'boot.json').read_text())
    if boot['boot_command'] != 'completed':
        raise ValueError('missing temporary boot')
    rows = [json.loads(l) for l in (path/'system-sample.jsonl').read_bytes()
            .splitlines(keepends=True) if l.endswith(b'\n')]
    samples = [r for r in rows if r.get('marble_camera_power', [0]*64)[39]]
    if len(samples) < 2:
        raise ValueError('waiting for completed standby')
    # The opt-in stream survey runs after the power lease has been released.
    # Ignore an in-flight first sample only while the later counter is filling.
    if len(samples[-1]['marble_receiver_probe'])==176 and samples[-1]['marble_receiver_probe'][168]:
        samples=[r for r in samples if r['marble_receiver_probe'][168]]
        if len(samples)<2:
            raise ValueError('waiting for repeated IFE observation')
    first = samples[0]['marble_receiver_probe']
    for row in samples:
        p = row['marble_camera_power']
        if len(first)>=104 and first[57]==4 and any(p[58:62]):
            raise ValueError('unexpected nonzero initial source configuration')
        if len(first)>=128 and first[100]==4:
            # The survey lists IFE_LITE before CSID. Acquisition reverses this pair.
            if first[109:116]!=[p[51+i] for i in (0,1,2,5,4,3,6)]:
                raise ValueError('receiver gate rollback differs from initial survey')
        if (p[32:34] != [12, 0] or p[38:45] != [736, 1, 6, 201, 0, 78644800, 736]
                or p[45] != 0x43524301 or row['marble_receiver_probe'] != first):
            raise ValueError('unstable receiver survey, standby or cleanup failure')
    return dict(image_sha256=boot['image_sha256'], observations=len(samples), **decode(first))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    print(json.dumps(run(parser.parse_args().run), indent=2))
