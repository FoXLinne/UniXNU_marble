from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from marble_camera_interconnect import check_tree
if not __debug__:
    raise RuntimeError('checks require assertions')
tree=(Path(__file__).resolve().parents[2]/'firmware/source/Resources/DTBs/marble.dts').read_text()
check_tree(tree)
for token in ('parent-node = <0x46e>;','parent-node = <0x465>;','parent-node = <0x462>;',
              'node-name = "level1-ifelite";','interconnect-names = "cam_hf_0";',
              'interconnects = <0x343 0x10 0x48 0x200>;','client-name = "ife3";'):
    try:
        check_tree(tree.replace(token,''))
    except ValueError:
        continue
    raise AssertionError(token)
try:
    check_tree(tree+tree)
except ValueError:
    pass
else:
    raise AssertionError('ambiguous board')
print('PASS IFE Lite CPAS parent chain, HF port, missing client and ambiguous board')
