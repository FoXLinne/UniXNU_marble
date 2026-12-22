#!/usr/bin/env python3
"""Audit, temporarily boot the attached marble, then collect dedicated USB snapshots."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re
import subprocess
import time
from check_ios27_candidate import check, require, digest, save, DEVICE
from marble_sensor_usb import collect, now

SERIAL = '4865574'
FASTBOOT = ['fastboot','-s',SERIAL]


def read(*cmd):
    return subprocess.check_output(cmd,timeout=8,text=True,stderr=subprocess.STDOUT).strip()


def getvar(key):
    result = read(*FASTBOOT,'getvar',key)
    match = re.search(r'^'+re.escape(key)+r':\s*(\S+)',result,re.M)
    require(match, 'Missing fastboot variable '+key)
    return match[1]


def record(candidate, audit, run, state):
    path = DEVICE/'CURRENT.json'
    current = json.loads(path.read_text())
    current['work_focus']='marble / 24B119 / native 16 KiB / pre-mount RAM sensor capture'
    current['updated_at']=datetime.now().astimezone().isoformat()
    current['physical_test'][candidate.parent.name] = dict(
        candidate=str(candidate),sha256=audit['image_sha256'],kernel_sha256=audit['kernel_sha256'],
        audit=str(candidate.parent/'host-audit.json'),evidence=str(run),**state)
    save(path,current)


def launch(candidate,duration):
    audit=check(candidate)
    require(audit['sensor_only'], 'Only audited sensor images are supported')
    save(candidate.parent/'host-audit.json',audit)
    print(json.dumps(audit,indent=2),flush=True)
    report=json.loads(candidate.read_text())
    image=Path(report['image'])
    require(image.parent==candidate.parent and image.name=='marble_ios27_temporary_boot.img',
            'Unexpected image path')
    run=candidate.parent.parent/candidate.parent.name.replace('native16k-','device-')/datetime.now().strftime('%Y%m%d-%H%M%S')
    run.mkdir(parents=True)
    state=dict(started=now(),status='pending',boot_args=report['boot_args'])
    def update(status):
        state.update(status=status,time=now())
        save(run/'boot.json',state)
        record(candidate,audit,run,state)
        print(status,run,flush=True)
    update('pending')
    if not read('fastboot','devices'):
        for key,expected in [('ro.product.device','marble'),('ro.serialno',SERIAL)]:
            require(read('adb','-s',SERIAL,'shell','getprop',key)==expected,'ADB device mismatch')
        subprocess.run(['adb','-s',SERIAL,'reboot','bootloader'],timeout=12,check=True)
        update('adb reboot bootloader')
        end=time.monotonic()+45
        while time.monotonic()<end and not read('fastboot','devices'):
            time.sleep(.4)
    require(read('fastboot','devices').split()==[SERIAL,'fastboot'],'Expected a single marble bootloader')
    require(getvar('product')=='marble' and getvar('is-userspace')=='no','Unexpected bootloader')
    capacity=int(getvar('max-download-size'),0)
    require(image.stat().st_size<=capacity and digest(image)==audit['image_sha256'],'Capacity or digest mismatch')
    state.update(serial=SERIAL,product='marble',capacity=capacity,image_sha256=audit['image_sha256'])
    update('fastboot boot pending')
    result=subprocess.run(FASTBOOT+['boot',str(image)],timeout=90,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
    (run/'fastboot.log').write_text(result.stdout)
    print(result.stdout,flush=True)
    result.check_returncode()
    update('RAM image accepted, awaiting sensor USB')
    time.sleep(12)  # let the firmware finish USB enumeration and the AP handoff
    try:
        result=collect(run/'sensors.jsonl',duration)
        state['result']=result
        update(result['status'])
        print(json.dumps(result,indent=2),flush=True)
        return 0 if result['status']=='all-four' else 2
    except Exception as exc:
        state['error']=str(exc)
        update('capture failed')
        raise


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('candidate',type=Path)
    parser.add_argument('--duration',type=float,default=20)
    args=parser.parse_args()
    require(0 < args.duration <= 300,'Invalid capture duration')
    raise SystemExit(launch(args.candidate.resolve(), args.duration))
