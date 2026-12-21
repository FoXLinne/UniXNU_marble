"""24B119 MobileGestalt camera discovery for Marble's RAM-only desktop test."""
import struct


def publish(tree, stock, *, front=False):
    def child(node, name):
        key = name.encode() + b'\0'
        result = [r for r in node[1] if r[0].get('name') == key]
        if len(result) != 1:
            raise ValueError('expected one ' + name)
        return result[0]

    # Import only presence flags verified by real captures. No ISP bindings,
    # MMIO, Apple-specific image processing or strobe capabilities.
    additions = []
    cameras = ('camera-rear', 'camera-front') if front else ('camera-rear',)
    for parent, node, keys in [('product', 'camera', ('flash',)), ('arm-io', 'isp', cameras)]:
        target = child(tree, parent)
        name = node.encode() + b'\0'
        if any(n[0].get('name') == name for n in target[1]):
            raise ValueError('duplicate camera capability node ' + node)
        reference = child(child(stock, parent), node)[0]
        props = {'name': name}
        for key in keys:
            if reference.get(key) != struct.pack('<I', 1):
                raise ValueError('unexpected reference property ' + key)
            props[key] = reference[key]
        additions.append((target, (props, [])))
    for target, addition in additions:
        target[1].append(addition)
