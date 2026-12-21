#!/usr/bin/env python3
"""Offline GC02M1 timing evidence from the matching Marble HAL and driver."""
import argparse
import hashlib
import json
import struct
from pathlib import Path
from marble_camera_receiver import MODULE_SHA

HAL_SHA = 'da47b03f516d91b6af9b745c75b23410d43fdeb032e97851f0b62088e34b11e8'
SENSOR_SHA = '1b9863863b3fa225c8e642cb95b08b44f545bd25db3e753de8ed02a02414071b'


def timing(modes):
    sensor, = (s for s in modes if s['sha256']==SENSOR_SHA)
    mode, = sensor['modes']
    stream, = mode['streams']
    if (sensor['sensor']['slot']!=3 or sensor['sensor']['expected_chip']!=0x2e0
            or (mode['phy'],mode['lanes'],mode['lane_assign'])!=('D-PHY',1,0)
            or stream!={'vc':0,'data_type':43,'bits':10,'width':1600,'height':1200}
            or mode['output_pixel_clock_hz']!=67200000 or mode['settle_time_ns']!=24):
        raise ValueError('unexpected macro mode')
    rate = mode['output_pixel_clock_hz']*stream['bits']//mode['lanes']
    # Both HAL call sites widen the input to 64 bits before multiplication.
    wire = mode['settle_time_ns']*200000000
    count = wire*0xabcc77118461cefd >> (64+27)
    if count != wire//200000000 or count>255:
        raise ValueError('unrepresentable settle count')
    ui_ps = (10**12//(rate//2))//2
    sheng = (85000+6*ui_ps)//(10**12//400000000)-6
    return dict(phy=1, lanes=1, lane_assign=0, lane_enable='0x81',
                nominal_bits_per_second=rate, hal_scaled=wire, settle_low=count,
                settle_high=count>>8, sheng_formula_for_comparison=sheng,
                phy_programmed=False, frame_verified=False)


def inspect(hal, module, modes):
    if hashlib.sha256(hal).hexdigest()!=HAL_SHA or hashlib.sha256(module).hexdigest()!=MODULE_SHA:
        raise ValueError('unexpected HAL or kernel module')
    def word(buf, pc):
        return struct.unpack_from('<I',buf,pc)[0]
    for base in (0xd9a818,0xde33d4):
        if [word(hal,base+i) for i in (0,4,8,24,32)]!=[
                0x5298400c,0x72a17d6c,0xb940750a,0xb940850b,0x9b0c7d6b]:
            raise ValueError('HAL multiplier or resolution field changed')
    text = memoryview(module)[0x1000:]
    ro = memoryview(module)[0x231768:]
    ops = {0x125ad4:0x52801026,0x1261f8:0xd299dfa9,0x1261fc:0xf2b08c29,
           0x12620c:0xf2cee229,0x126210:0xf2f57989,0x126218:0x9bc97d68,
           0x126220:0xd35bfd09,0x126230:0xd35b891c,0x126234:0x53083d36,
           0x1262dc:0x2a1c03e0,0x1262f0:0x2a1603e0}
    if any(word(text,at)!=insn for at,insn in ops.items()):
        raise ValueError('driver conversion changed')
    dispatch = [0x1262bc+4*i for i in ro[0x74d0b:0x74d13]]
    if ro[0x74d00]!=0 or dispatch[2:4]!=[0x1262d0,0x1262e4]:
        raise ValueError('lane or timing dispatch changed')
    return dict(hal_sha256=HAL_SHA,module_sha256=MODULE_SHA,**timing(modes))


def lane_plan(module, sensor):
    """Return the non-combo D-PHY common and lane portion only, excluding IRQs."""
    if hashlib.sha256(module).hexdigest()!=MODULE_SHA or hashlib.sha256(sensor).hexdigest()!=SENSOR_SHA:
        raise ValueError('unknown camera module or mode')
    base, = struct.unpack_from('<I',sensor,184)
    entries = {}
    for i in range(204,base,56):
        name = sensor[i+4:i+36].partition(b'\0')[0].decode()
        if name in ('mipiFlags','isComboMode','laneAssign','resolutionData'):
            ref, = struct.unpack_from('<I',sensor,i)
            at,size = struct.unpack_from('<II',sensor,i+48)
            entries[name] = ref,sensor[base+at:base+at+size]
    mode = struct.unpack('<67I',entries['resolutionData'][1])
    if (entries['mipiFlags']!=(mode[54],b'') or mode[53] or mode[24]!=24 or
            entries['isComboMode'][1]!=bytes(1) or entries['laneAssign'][1]!=bytes(2)):
        raise ValueError('expected no MIPI flags, no combo mode, lane 0')
    # cam_cmd_buf_parser 0x1254fc masks flag bit 1. No flag for GC02M1.
    # cam_csiphy_config_dev skips type 4 and conditionally skips type 7.
    data = memoryview(module)[0x163bb0:]
    def records(off,count):
        return struct.iter_unpack('<4I',data[off:off+16*count])
    ops = []
    for off,v,delay,kind in records(0x8e430,4):
        if kind not in (0,1):
            raise ValueError('common type')
        ops.append((off,0x81 if kind==1 else v,delay))
    for lane in range(5):
        for off,v,delay,kind in records(0x8e570+lane*800,23):
            if kind in (4,7):
                continue
            if kind not in (0,2):
                raise ValueError('unknown lane type')
            ops.append((off,24 if kind==2 else v,delay))
    if (len(ops)!=91 or any(r%4 or r>=0x2000 or v>255 or t>1 for r,v,t in ops)
            or sum(t for _,_,t in ops)!=5):
        raise ValueError('bad lane profile')
    return b''.join(struct.pack('<HBB',*op) for op in ops)



def reset_exit(records, *, three_phase, combo, mixed):
    """Only the pinned single D-PHY acquisition is implemented."""
    if three_phase is not False or combo is not False or mixed is not False:
        raise ValueError('unsupported PHY acquisition')
    if list(records) != [(0x1000,2,0,5),(0x1000,0,0,8),(0x1000,14,3048,6)]:
        raise ValueError('unexpected 2.1.3 exit table')
    return (0x1000,2,0,5)


def reset_evidence(module, sensor):
    # Verify both binary identities and the non-combo lane configuration first.
    lane_plan(module,sensor)
    data,ro,text = (memoryview(module)[i:] for i in (0x163bb0,0x231768,0x1000))
    counts=struct.unpack_from('<7I',data,0x8e3c8+40)
    if counts!=(11,20,4,2,3,23,28):
        raise ValueError('unexpected CSIPHY table sizes')
    # The first acquire stores is_3phase into g_csiphy[cell]+8. Confirm
    # the store and the branch polarity for the D-PHY and C-PHY handlers.
    ops={0x128bd4:0x35000188,0x128be4:0x385d63a7,0x128bf0:0x9b0970c9,
         0x128bf4:0x39002127,0x129690:0x9b0c3dce,0x129694:0x394021ce,
         0x129698:0x35fffd6e,0x12969c:0x1400000a,0x1296bc:0x394021ce,
         0x1296c0:0x34fffc2e}
    dispatch=[0x129678+4*x for x in struct.unpack_from('<6H',ro,0x74d26)]
    if (any(struct.unpack_from('<I',text,pc)[0]!=insn for pc,insn in ops.items())
            or b'is_3phase' not in bytes(ro[0x269eb:0x269eb+70]).split(b'\0')[0]
            or [dispatch[k-5] for k in (5,6,8)]!=[0x129678,0x1296a0,0x1296d0]):
        raise ValueError('unexpected reset dispatch')
    enter=list(struct.iter_unpack('<4I',data[0x8e470:0x8e490]))
    if enter!=[(0x1014,0,0,1),(0x1000,1,1,0)]:
        raise ValueError('unexpected reset entry')
    records=struct.iter_unpack('<4I',data[0x8e490:0x8e4c0])
    offset,value,delay,kind=reset_exit(records,three_phase=False,combo=False,mixed=False)
    return dict(reset_enter_records=len(enter),reset_exit_type=kind,reset_exit_offset=hex(offset),
                reset_exit_value=value,reset_exit_delay_us=delay,irq_records=counts[0],
                acquisition='first, non-combo D-PHY',reset_executed=False)


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('hal','module','modes'):
        parser.add_argument(arg,type=Path)
    parser.add_argument('--macro',type=Path,help='Pinned GC02M1 module for the optional lane plan')
    parser.add_argument('--lanes-out',type=Path,help='Local common and lane records, no reset or IRQs')
    args = parser.parse_args()
    module = args.module.read_bytes()
    result = inspect(args.hal.read_bytes(),module,json.loads(args.modes.read_text()))
    if args.macro:
        sensor = args.macro.read_bytes()
        plan = lane_plan(module,sensor)
        result.update(reset_evidence(module,sensor))
        result.update(lane_records=len(plan)//4, lane_sha256=hashlib.sha256(plan).hexdigest())
        if args.lanes_out:
            args.lanes_out.write_bytes(plan)
    elif args.lanes_out:
        parser.error('--macro required to emit lane records')
    print(json.dumps(result,indent=2))
