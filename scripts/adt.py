"""Read and write the device tree embedded in a marble boot image."""
import struct


def read_adt(data, offset=0):
    count, children = struct.unpack_from('<II', data, offset)
    offset += 8
    properties, nodes = {}, []
    for _ in range(count):
        name, length = struct.unpack_from('<32sI', data, offset)
        offset += 36
        length &= 0x7fffffff
        properties[name.split(b'\0', 1)[0].decode()] = data[offset:offset + length]
        offset += (length + 3) & ~3
    for _ in range(children):
        child, offset = read_adt(data, offset)
        nodes.append(child)
    return (properties, nodes), offset


def write_adt(tree):
    properties, children = tree
    data = bytearray(struct.pack('<II', len(properties), len(children)))
    for name, value in properties.items():
        data += struct.pack('<32sI', name.encode(), len(value))
        data += value + bytes(-len(value) % 4)
    return bytes(data) + b''.join(write_adt(child) for child in children)
