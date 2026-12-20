#!/usr/bin/env python3
"""Verify a hardware run against its audited boot image and summarize the USB trace."""
import argparse
from collections import Counter
from datetime import datetime
from pathlib import Path
import hashlib
import json


def require(value, message):
    if not value:
        raise ValueError(message)


def summarize(run):
    boot=json.loads((run/'boot.json').read_text())
    root=run.parent.parent/run.parent.name.replace('device-','native16k-',1)
    report=json.loads((root/'candidate.json').read_text())
    audit=json.loads((root/'host-audit.json').read_text())
    require(boot['serial']=='4865574' and boot['product']=='marble' and audit['sensor_only'] and
            audit['status']=='host-audited' and report['image_sha256']==audit['image_sha256']==boot['image_sha256']
            ==hashlib.sha256(Path(report['image']).read_bytes()).hexdigest(),'Mismatched boot evidence')
    raw=(run/'fastboot.log').read_text().splitlines()
    require(any(line.startswith('Booting') and 'OKAY' in line for line in raw),'Missing fastboot acceptance')
    streams=[run/'sensors.jsonl']
    if (run/'late.jsonl').exists():
        streams.append(run/'late.jsonl')
    rows=[json.loads(line) for p in streams for line in p.read_text().splitlines()]
    require(rows,'No USB frames')
    unique=[]
    counts=Counter()
    last={}
    for row in rows:
        require(not row.get('error') and not any(row[k] for k in ('ufs_stage','ufs_reads','ufs_writes')),
                'Unexpected storage activity')
        require(row['sequence'] and not row['sequence']&1 and row['uptime'],'Invalid snapshot')
        if unique and row['sequence']==unique[-1]['sequence']:
            require(row['uptime']==unique[-1]['uptime'] and not row['samples'],'Changed duplicate snapshot')
            continue
        require(not unique or (row['sequence']>unique[-1]['sequence'] and row['uptime']>unique[-1]['uptime']),
                'Snapshot clock reversed')
        unique.append(row)
        for s in row['samples']:
            key=s['sensor']
            require(s['ticks']>last.get(key,0) and int(row['suids'][key],16) and 400 in row['services'],
                    'Stale sample or missing service')
            last[key]=s['ticks']
            counts[key]+=1
    r=unique[-1]
    rpc_states=[]
    for row in unique:
        v=row.get('rpc')
        if not v or (rpc_states and rpc_states[-1]['rpc']==v):
            continue
        if 'trial' in v:
            trial=v['trial']
            if 'capabilities' in v:
                cap=v['capabilities']
                require(0<=trial<2 and (v['pd'],v['slot_shift'],v['control_slot'],v['tgid'],v['attach_offset'])==
                        (0 if v['phase']=='capabilities' else 2,6,0,101,2048 if trial else 640),'Invalid DMA trial')
                require(v['failed'] or row.get('sensor_pd',{}).get('state')=='up','RPC without PD UP')
                require(cap['status'] in ('pending','ok','0x8000040e','0x80000600','other_error') and
                        0<=cap.get('nonzero_words',0)<=cap.get('changed_words',0)<=255,'Invalid DSP capability counts')
                if not v['failed'] and v['phase']!='capabilities':
                    require(cap['status']!='pending' and 'changed_words' in cap,'Missing capability reply')
                if rpc_states and not v['failed']:
                    old=rpc_states[-1]['rpc'].get('capabilities',{})
                    require(old.get('status')=='pending' or old==cap,'Capability evidence changed')
            elif 'control_slot' in v:
                require(0<=trial<3 and (v['pd'],v['slot_shift'],v['control_slot'],v['tgid'])==
                        (2,6,int(trial==0),101 if trial==2 else 1),'Invalid stock FastRPC variant')
                require(v['failed'] or row.get('sensor_pd',{}).get('state')=='up','Attach without PD UP')
            else:
                require(0<=trial<4 and (v['pd'],v['slot_shift'])==((2,6),(2,8),(0,8),(0,6))[trial],
                        'Invalid FastRPC variant')
            require(v.get('prior_attach_retries',v.get('prior_erpc'))==trial,'Inconsistent FastRPC variant')
            if 'prior_attach_codes' in v:
                codes=v['prior_attach_codes']
                require(len(codes)==trial and all(code in ('0x8000040e','0x80000600') for code in codes),
                        'Invalid FastRPC attach history')
                if rpc_states:
                    prev_codes=rpc_states[-1]['rpc'].get('prior_attach_codes',[])
                    require(codes[:len(prev_codes)]==prev_codes,'FastRPC history changed')
            if rpc_states:
                prev=rpc_states[-1]['rpc']
                require(not prev.get('failed') and prev['trial']<=trial and
                        (prev['trial']==trial or prev['phase'] in ('capabilities','attach')),'Invalid FastRPC retry')
        rpc_states.append(dict(sequence=row['sequence'],time=row['time'],rpc=v))
    if rpc_states:
        require(r.get('rpc')==rpc_states[-1]['rpc'],'Lost FastRPC state')
    diag=json.loads((run/'sensors.diag.json').read_text()) if (run/'sensors.diag.json').exists() else {}
    reverse=[]
    for row in unique:
        v=row.get('reverse')
        if not v or (reverse and reverse[-1]['reverse']==v):
            continue
        if reverse:
            prev=reverse[-1]['reverse']
            require(v['calls']>prev['calls'] and v['served_bytes_saturated']>=prev['served_bytes_saturated'],
                    'Reverse listener counters regressed')
        require(v['read_data']==bool(v['served_bytes_saturated']) and (not v['read_data'] or v['apps_std_open']),
                'Invalid reverse read evidence')
        reverse.append(dict(sequence=row['sequence'],reverse=v))
    detail={}
    for row in unique:
        if 'slpi_crash_prefix' in row:
            detail['slpi_crash_prefix']=row['slpi_crash_prefix']
        v=row.get('registry_ram')
        if v is None:
            continue
        prev=detail.get('registry_ram',{})
        require(all(prev.get(k,0)<=v[k] for k in ('calls','errors','created','written','read','json_opens','config_entries'))
                and max(v['created'],v['json_opens'],v['config_entries'],v['errors'])<=v['calls']<=4095,
                'Invalid RAM registry counters')
        if 'reverse' in row:
            require(row['reverse']['calls']==v['calls'] and row['reverse']['served_bytes_saturated']==min(v['read'],65535),
                    'Inconsistent registry evidence')
        detail['registry_ram']=v
    pd_states=[]
    for row in unique:
        pd=row.get('sensor_pd')
        if pd and (not pd_states or pd_states[-1]['sensor_pd']!=pd):
            pd_states.append(dict(sequence=row['sequence'],sensor_pd=pd))
    if reverse:
        detail['reverse']=reverse[-1]['reverse']
        if len(reverse)>100:
            detail.update(reverse_observed=len(reverse),reverse_first=reverse[:12],reverse_last=reverse[-12:])
        else:
            detail['reverse_transitions']=reverse
    return dict(**detail,
                **({'sensor_pd_transitions':pd_states} if pd_states else {}),run=run.name,image=report['image'],image_sha256=report['image_sha256'],
                kernel_sha256=report['kernel_sha256'],usb_frames=len(rows),unique_frames=len(unique),
                seconds=round((datetime.fromisoformat(r['time'])-datetime.fromisoformat(rows[0]['time'])).total_seconds(),3),
                kernel_ready=diag.get('kernel-ready'),adsp_stage=r['adsp'][0],slpi_stage=r['slpi'][0],
                slpi_ready_ms=r['slpi'][8],slpi_fatal=any(bool(v['slpi'][3]&1) for v in rows if abs(v['slpi'][0])>=11),
                glink_up=bool(r['slpi'][11]&1),glink_dropped=r['slpi'][13],
                fastrpc_channel=r.get('fastrpc_channel'),rpc=r.get('rpc'),rpc_transitions=rpc_states,services=r['services'],
                frames_with_ssc=sum(400 in v['services'] for v in unique),
                lookup_round=r.get('lookup_round'),control_suids=r.get('controls'),
                ssc_rx=r['ssc'][2],lookup_events=r['ssc'][3],decode_errors=r['ssc'][4],
                queue_errors=r['ssc'][5],qmi_responses=r['ssc'][9],qmi_error=r['ssc'][10],
                lookup_reply_mask=r['ssc'][11],suid_mask=r['ssc'][12],suids=r['suids'],
                requested=r['requested'],valid_events=r['ssc'][14],
                samples={k:counts[k] for k in r['suids']},ufs_max={k:max(row[k] for row in rows)
                    for k in ('ufs_stage','ufs_reads','ufs_writes')},
                input_sha256={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in streams})


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    args=parser.parse_args()
    result=summarize(args.directory.resolve())
    text=json.dumps(result,indent=2)
    (args.directory/'verified.json').write_text(text+'\n')
    print(text)
