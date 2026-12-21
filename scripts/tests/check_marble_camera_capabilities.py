"""The discovery opt-in must never import an Apple ISP driver or MMIO."""
import copy
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from marble_camera_capabilities import publish

if not __debug__:
    raise RuntimeError('checks require assertions')


def node(name, *children, **properties):
    return ({'name': name.encode() + b'\0', **properties}, list(children))


one = struct.pack('<I', 1)
stock = node('device-tree',
             node('product', node('camera', flash=one, depth=one)),
             node('arm-io', node('isp', compatible=b'AppleISP', reg=bytes(48),
                                 **{'camera-rear': one, 'camera-front': one})))
bare = node('device-tree', node('product'), node('arm-io'))
actual = copy.deepcopy(bare)
publish(actual, stock)
assert actual == node('device-tree', node('product', node('camera', flash=one)),
                      node('arm-io', node('isp', **{'camera-rear': one})))
bad = copy.deepcopy(stock)
bad[1][1][1][0][0]['camera-rear'] = b'\x01'
for source, target in [(bad, bare), (stock, actual), (stock, node('device-tree', node('product'))),
                       (stock, node('device-tree', node('product'), node('arm-io', node('isp')))),
                       (stock, node('device-tree', node('product'), node('arm-io'), node('arm-io')))]:
    before = copy.deepcopy(target)
    try:
        publish(target, source)
    except ValueError:
        assert target == before
    else:
        raise AssertionError('ambiguous or malformed tree accepted')
print('PASS camera discovery allowlist, duplicate rejection, fail without partial publication')

both = copy.deepcopy(bare)
publish(both, stock, front=True)
expected = copy.deepcopy(actual)
expected[1][1][1][0][0]['camera-front'] = one
assert both == expected
bad = copy.deepcopy(stock)
del bad[1][1][1][0][0]['camera-front']
target = copy.deepcopy(bare)
try:
    publish(target, bad, front=True)
except ValueError:
    assert target == bare
else:
    raise AssertionError('missing front camera flag accepted')
print('PASS exact front/rear flags, no ISP MMIO or unverified capabilities')
