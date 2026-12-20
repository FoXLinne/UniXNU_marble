#!/usr/bin/env python3
import sys
from pathlib import Path
from copy import deepcopy
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from marble_camera_phy import SENSOR_SHA, timing, inspect

if not __debug__:
    raise RuntimeError('assertions required')
mode = dict(phy='D-PHY',lanes=1,lane_assign=0,settle_time_ns=24,output_pixel_clock_hz=67200000,
            streams=[dict(vc=0,data_type=43,bits=10,width=1600,height=1200)])
data = [dict(sensor=dict(slot=3,expected_chip=736),sha256=SENSOR_SHA,modes=[mode])]
result = timing(data)
assert result['hal_scaled']==4800000000 and result['settle_low']==24 and not result['settle_high']
assert result['sheng_formula_for_comparison']==31 and result['lane_enable']=='0x81'
for key,value in [('phy','C-PHY'),('lanes',2),('lane_assign',1),('settle_time_ns',0),
                  ('output_pixel_clock_hz',0),('streams',[])]:
    bad = deepcopy(data)
    bad[0]['modes'][0][key]=value
    try:
        timing(bad)
    except ValueError:
        continue
    raise AssertionError(key)
try:
    inspect(bytes(4),bytes(4),data)
except ValueError:
    pass
else:
    raise AssertionError('unmatched HAL')
print('PASS GC02M1 64-bit settle conversion, mode and binary identity checks')

from marble_camera_phy import reset_exit
records=[(0x1000,2,0,5),(0x1000,0,0,8),(0x1000,14,3048,6)]
for flags in range(8):
    for table in (records,records[:1],records[::-1],records+records[:1]):
        try:
            chosen=reset_exit(table,three_phase=bool(flags&1),combo=bool(flags&2),mixed=bool(flags&4))
        except ValueError:
            assert flags or table!=records
        else:
            assert not flags and table==records and chosen==(0x1000,2,0,5)
print('PASS single D-PHY reset choice, unsupported phase and combo, missing or extra exit records')
