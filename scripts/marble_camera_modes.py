"""Extract sensor register sequences and CSI-2 modes from verified marble modules.
This is an offline decoder. Do not send a script to a mismatched chip or execute
a non-write operation as a single register write.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path
from marble_camera_profile import parse


def decode(raw, profile):
    if hashlib.sha256(raw).hexdigest() != profile['sha256']:
        raise ValueError('module digest mismatch')
    if len(raw) < 204 or struct.unpack_from('<I', raw, 28)[0] + 4 != len(raw):
        raise ValueError('invalid module length')
    base, size, tag, trailer, nbytes = struct.unpack_from('<5I', raw, 184)
    if base < 204 or base + size != trailer or tag != 2 or trailer + nbytes + 4 != len(raw):
        raise ValueError('invalid module section bounds')
    sensor = parse(raw)
    for key in ('slot', 'name', 'addr_bytes', 'expected_chip', 'chip_register', 'sid'):
        if sensor[key] != profile[key]:
            raise ValueError('module identity mismatch: ' + key)
    records = {}
    for i in range(204, base, 56):
        ref = struct.unpack_from('<I', raw, i)[0]
        name = raw[i+4:i+36].partition(b'\0')[0].decode()
        off, size = struct.unpack_from('<II', raw, i+48)
        records[ref] = name, raw[base+off:base+off+size]

    def get(ref, name, size):
        if ref not in records or records[ref][0] != name or len(records[ref][1]) != size:
            raise ValueError('bad reference for ' + name)
        return records[ref][1]

    def words(data):
        return struct.unpack('<%dI' % (len(data)//4), data)

    def sequence(count, ref):
        rows = []
        for active, alt, addr, n, vals, aw, dw, op, has_delay, delay in struct.iter_unpack(
                '<10I', get(ref, 'regSetting', 40*count)):
            if active or get(alt, 'slaveAddr', 0) or aw != sensor['addr_bytes'] or dw not in (1, 2):
                raise ValueError('unsupported target or register width')
            if op not in (0, 1, 4) or not 1 <= n <= 4096 or (op != 1 and n != 1):
                raise ValueError('unsupported register operation')
            data = words(get(vals, 'registerData', n*4))
            if addr >= 1 << (8*aw) or max(data) >= 1 << (8*dw):
                raise ValueError('register overflow')
            us, = words(get(delay, 'delayUs', 4)) if has_delay == 1 else (0,)
            if has_delay not in (0, 1) or us > 1000000:
                raise ValueError('bad delay')
            rows.append(dict(op=op, address=addr, width=dw, values=data, delay_us=us))
        return rows

    root, = [k for k, (name, _) in records.items() if name == 'sensorDriverData']
    s = words(get(root, 'sensorDriverData', 620))
    if s[59] != 1 or s[112] != 1:
        raise ValueError('multiple revisions')
    init = words(get(s[113], 'initSettings', 28))
    _, _, count, ref = words(get(s[60], 'resolutionInfo', 16))
    lane_ref, = [k for k, (name, _) in records.items() if name == 'laneAssign']
    lane_assign, = struct.unpack('<H', get(lane_ref, 'laneAssign', 2))
    modes = []
    for m in struct.iter_unpack('<67I', get(ref, 'resolutionData', count*268)):
        streams = []
        for v in struct.iter_unpack('<15I', get(m[7], 'streamConfiguration', m[6]*60)):
            vc, = words(get(v[1], 'vc', 4*v[0]))
            streams.append(dict(vc=vc, data_type=v[2], width=v[5], height=v[6], bits=v[7]))
        fps, = struct.unpack('<d', struct.pack('<II', *m[17:19]))
        if (not streams or streams[0]['data_type'] != 0x2b or streams[0]['bits'] != 10
                or not 0 < fps <= 500 or m[21] not in (1,3,4) or m[25] not in (0,1)):
            raise ValueError('unexpected marble mode')
        # CamX resolutionData. The vendor settle field still needs the
        # target CSIPHY conversion. Do not write it as a timer count.
        if not m[14] or not m[24]:
            raise ValueError('invalid PHY timing')
        modes.append(dict(streams=streams, fps=round(fps, 3), lanes=m[21],
                          lane_assign=lane_assign, output_pixel_clock_hz=m[14],
                          settle_time_ns=m[24],
                          phy='C-PHY' if m[25] else 'D-PHY', line_length=m[10],
                          frame_length=m[11], settings=sequence(m[28], m[29])))
    return dict(sensor=sensor, sha256=profile['sha256'], init=sequence(init[1], init[2]),
                start=sequence(s[92], s[93]), stop=sequence(s[98], s[99]), modes=modes)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('profiles', type=Path)
    p.add_argument('modules', type=Path)
    p.add_argument('output', type=Path)
    p.add_argument('--macro-init', type=Path, help='Emit the pinned, non-streaming GC02M1 register pairs')
    args = p.parse_args()
    rows = []
    for prof in json.loads(args.profiles.read_text()):
        mod = args.modules / ('com.qti.sensormodule.' + prof['name'] + '.bin')
        row = decode(mod.read_bytes(), prof)
        rows.append(row)
        print(prof['slot'], prof['name'], len(row['init']), 'init operations,',
              len(row['modes']), 'modes')
    if [x['sensor']['slot'] for x in rows] != [0, 1, 2, 3]:
        raise ValueError('slot order')
    if args.macro_init:
        row = rows[3]
        data = row['init'] + row['modes'][0]['settings']
        if len(data) != 201 or any(v['width'] != 1 or v['op'] or v['delay_us'] for v in data):
            raise ValueError('unsupported GC02M1 transaction')
        pairs = bytes(b for v in data for b in (v['address'], *v['values']))
        if hashlib.sha256(pairs).hexdigest() != '4a8a663f381962a1a395d083385cd65551aa180ac9170e18c6d3fca113bdb35c':
            raise ValueError('unexpected GC02M1 init sequence')
        args.macro_init.write_bytes(pairs)
    args.output.write_text(json.dumps(rows, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    main()
