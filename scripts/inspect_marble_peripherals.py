#!/usr/bin/env python3
"""Offline inventory from a marble vendor EROFS image and the board's live DTS."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess


def inventory(image, dts):
    def content(name):
        return subprocess.check_output(['dump.erofs', '--cat', '--path='+name, image])

    def names(path):
        listing = subprocess.check_output(['dump.erofs', '--ls', '--path='+path, image], text=True)
        return sorted(re.findall(r'^\s*\d+\s+1\s+([\w.-]+)$', listing, re.M))

    def describe(name):
        raw = content(name)
        return dict(path=name, bytes=len(raw), sha256=sha256(raw).hexdigest())

    def cell(block, key):
        m = re.search(r'^\s*'+re.escape(key)+r' = <(0x[0-9a-f]+)>;', block, re.M)
        if not m:
            raise ValueError('missing '+key)
        return int(m[1], 16)

    sensors = {}
    files = {}
    for name in names('/etc/sensors/config'):
        if not name.endswith('.json'):
            continue
        path = '/etc/sensors/config/'+name
        raw = content(path)
        files[name] = sha256(raw).hexdigest()
        if not name.startswith('sm7475_'):
            continue
        for key, obj in json.loads(raw).items():
            if not key.endswith('_platform'):
                continue
            cfg = obj['.config']
            sensors[key] = dict(source=name, **{k:int(cfg[k]['data'], 0) for k in
                ('bus_type','bus_instance','slave_config','dri_irq_num','max_bus_speed_khz')})
    modules = [describe('/lib64/camera/'+n) for n in names('/lib64/camera')
               if n.startswith('com.qti.sensormodule.marble_') and n.endswith('.bin')]
    text = dts.read_text()
    routes = []
    controllers = {}
    for entry in re.finditer(r'^\t\tcam_\w+: qcom,((?:cci|csiphy|csid|ife)(?:-lite)?\d+)@([0-9a-f]+) \{\n(.*?)^\t\t\};', text, re.S|re.M):
        name, addr, block = entry.groups()
        props = block.split('{')[0]
        controllers[name] = dict(unit_address='0x'+addr, enabled='status = "disabled"' not in props)
        if not name.startswith('cci'):
            continue
        for sensor in re.finditer(r'^\t\t\tqcom,cam-sensor(\d+) \{(.*?)^\t\t\t\};',block,re.S|re.M):
            number, info = sensor.groups()
            slot = cell(info,'cell-index')
            if int(number)!=slot or 'status = "ok"' not in info:
                raise ValueError('unexpected slot or status')
            routes.append(dict(slot=slot, controller=name, master=cell(info,'cci-master'),
                               phy='csiphy'+str(cell(info,'csiphy-sd-index')), clock_hz=cell(info,'clock-rates'),
                               yaw=cell(info,'sensor-position-yaw'), roll=cell(info,'sensor-position-roll'),
                               actuator='actuator-src =' in info, eeprom=hex(cell(info,'eeprom-src'))))
    if len(modules)!=4 or sorted(r['slot'] for r in routes)!=[0,1,2,3]:
        raise ValueError('expected four marble camera slots and vendor module definitions')
    if not all(controllers[r[k]]['enabled'] for r in routes for k in ('controller','phy')):
        raise ValueError('camera route has disabled hardware')
    return dict(scope='stock config only, no chip ID or samples',dts_sha256=sha256(dts.read_bytes()).hexdigest(),
                sensors=sensors, config_sha256=files, hals=content('/etc/sensors/hals.conf').decode().splitlines(),
                camera_modules=modules, camera_routes=routes, controllers=controllers)

if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor',type=Path)
    parser.add_argument('--dts',type=Path,default=Path(__file__).resolve().parents[1]/'firmware/inputs/marble_live.dts')
    args=parser.parse_args()
    print(json.dumps(inventory(args.vendor,args.dts),indent=2))
