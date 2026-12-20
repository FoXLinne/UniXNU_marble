#!/usr/bin/env python3
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from marble_camera_arc_result import decode

if not __debug__:
    raise RuntimeError('checks require assertions')
d = [0]*48
d[0], d[2] = 10, 1
d[6:10] = [5, 2]*2
d[10:14] = [0x10100]*4
d[15:22] = [192, 64, 0x80000005, 1, 0x4444003e, 0x8000, 0x8407]
d[24:33] = [0, 16, 48, 64, 128, 192, 256, 320, 384]
d[34:40] = [0, 48, 64, 128, 192, 256]
assert decode(d)['pll_verified']
for bad in (2, 4, 6, 8, 10, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 29, 36):
    row = d.copy()
    row[bad] ^= 0x10000 if bad == 10 else 1
    try:
        decode(row)
    except ValueError:
        continue
    raise AssertionError(bad)
for stage in range(1,10):
    d[0] = stage
    assert not decode(d)['pll_verified']
print('PASS ARC reports require repeat reads, voltage table, proper lock and restoration')

trial = [0]*64
trial[0:3] = [10,0x20700,1]
trial[6:10] = [0,1]*2
trial[10:14] = [0x10101]*4
trial[16:22] = [64,0x80000005,1,0x4444003e,0x8000,0x8407]
trial[24:33] = [0,16,192,224,256,320,384,416,448]
trial[34:40] = [0,64,128,192,256,384]
trial[40:50] = [3,0,0x10101,2,1,2,0,0,0x10101,1]
trial[54] = 5
assert decode(trial)['temporary_mxc_verified'] and decode(trial)['pll_verified']
for i in (1,26,35,40,41,42,43,44,45,46,47,48,49,54):
    bad = trial.copy()
    bad[i] ^= 0x10000 if i in (42,48) else 1
    try:
        decode(bad)
    except ValueError:
        continue
    raise AssertionError(i)
print('PASS MXC acquisition and release require verified independent readbacks')

roots = trial + [0]*40
roots[50:54] = [0x80000000]*4
roots[57] = 4
roots[58:64] = [0x80000000]*6
roots[74:82] = [0x80000370,0x80000001,0x800004b0,0x80000001]*2
roots[83] = 4
roots[84:88] = roots[92:96] = roots[50:54]
roots[88:92] = [0x105,0x301,0x301,0x301]
assert decode(roots)['roots_verified']
assert decode(roots)['phy_requests_decoded']==[dict(rail='ldob5',mv=880,enable=1),
                                               dict(rail='ldoc10',mv=1200,enable=1)]
for i in [0,50,58,63,74,81,82,83,84,88,90,93,99]:
    bad = roots.copy()
    bad[i] ^= 1
    try:
        decode(bad)
    except ValueError:
        continue
    raise AssertionError(i)
print('PASS parent, peer exclusion, paired rail requests and full root rollback')

gates = roots + [0]*24
assert decode(gates)['roots_verified'] and not decode(gates)['branches_verified']
gates[84:88] = [0]*4
gates[100:102] = [4,7]
gates[102:109] = [0x221]*7
gates[109:116] = [0x80000220]*7
assert decode(gates)['branches_verified']
for i in [65,68,69,100,101,*range(84,88),*range(102,116)]:
    bad = gates.copy()
    bad[i] ^= 1
    try:
        decode(bad)
    except ValueError:
        continue
    raise AssertionError(i)
gates[57],gates[100] = 3,2
assert not decode(gates)['branches_verified']
print('PASS seven branches, active roots, cold CPAS inputs and failed acquisition')

fabric = gates + [0]*32
fabric[57] = fabric[100] = fabric[116] = 4
fabric[64:68] = [0x80000220,0,0x80000220,0x80000220]
fabric[70:74] = [0x80000000,0]*2
fabric[117:121] = fabric[153:157] = [1,2,2,1]
fabric[121:133] = [0x80000220]*12
fabric[134:136] = [2,3]
fabric[136:143] = [0,0x20b,0,0x203,0x221,0x221,0x221]
fabric[143:150] = [0x80000000,0]*2+[0x80000220]*3
assert decode(fabric)['fabric_verified'] and decode(fabric)['branches_verified']
for i in [*range(64,74),*range(117,133),*range(134,157)]:
    bad = fabric.copy()
    bad[i] ^= 1
    try:
        decode(bad)
    except ValueError:
        continue
    raise AssertionError(i)
axi=fabric.copy()
axi[117:121]=axi[153:157]=[1,0x80000110,0x80000110,1]
axi[133]=0x80000000
axi[157:160]=[0x41584901,0x111,0x111]
assert decode(axi)['gcc_axi']['both_running_observed']
for i in (117,118,119,120,133,153,154,155,156,157,158,159):
    bad=axi.copy()
    bad[i]^=1
    try:
        decode(bad)
    except ValueError:
        continue
    raise AssertionError(i)
axi[158]|=0x80000000
assert decode(axi)['gcc_axi']['requests_verified'] and not decode(axi)['gcc_axi']['both_running_observed']
axi[157]=1
assert not decode(axi)['gcc_axi']['requests_verified']
print('PASS GCC AXI request versus halt, cold state, previous modes and restoration')
fabric[116]=1
fabric[0]=7
fabric[100],fabric[57]=2,2
fabric[40]=0
assert not decode(fabric)['fabric_verified']
print('PASS fabric clock plan, shared peer exclusion, restoration and early rejection')

ife = fabric + [0x49464501,1024,0x48000080,0x60000060,0x1000,128,13,0]*2
assert decode(ife)['ife']['no_overlap_observed']
ife[167]=1
assert not decode(ife)['ife']['stable']
ife[175]=1
assert decode(ife)['ife']['stable'] and not decode(ife)['ife']['no_overlap_observed']
ife[175]=14
try:
    decode(ife)
except ValueError:
    pass
else:
    raise AssertionError('overlap count')
print('PASS stream survey rejects changing counts and preserves existing IFE ownership')
