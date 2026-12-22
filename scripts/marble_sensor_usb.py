"""Read the dedicated, fixed-size pre-mount snapshot from RootStage."""
import json
import struct
import time
from datetime import datetime, timezone
from root_control import RootUsb

NAMES = ('accel','gyro','ambient_light','proximity')


def now():
    return datetime.now(timezone.utc).isoformat()


def snapshot(raw, last):
    if len(raw) != 512:
        raise ValueError('Invalid MSN1 record length')
    w = struct.unpack('<128I',raw)
    signed = struct.unpack('<128i',raw)
    if w[:2] != (0x314e534d,1) or not w[2] or w[2]&1 or w[3] != 512:
        raise ValueError('Invalid MSN1 record header')
    reads,writes,uptime = struct.unpack_from('<3Q',raw,448)
    slpi,ssc = signed[20:36],signed[36:52]
    row = dict(time=now(),sequence=w[2], uptime=uptime, adsp=signed[4:20], slpi=slpi, ssc=ssc,
               ufs_stage=w[125],ufs_reads=reads,ufs_writes=writes,requested=w[118],
               service_count=w[119],services=w[96:96+min(w[119],16)],suids={},
               min_advertised_millihz=w[120:124], stream_types=list(raw[496:500]),samples=[])
    if w[119]<=8 and w[104]==0x3152534d:
        row['registry_ram']=dict(created=w[105],written=w[106],read=w[107],json_opens=w[108],
                                 config_entries=w[109],last_error=dict(tag='%04x'%(w[110]>>16),
                                 method=(w[110]>>8)&255,status=w[110]&255),errors=w[111]>>16,calls=w[111]&65535)
    if w[119]<=8 and w[104]==0x3143534d and slpi[0]<0:
        row['slpi_crash_prefix']=raw[420:448].split(b'\0',1)[0].decode('ascii','replace')
    row['fastrpc_channel'] = slpi[2]
    row['lookup_round'] = slpi[6]
    if w[35]>>24==0x53 and slpi[0]==13:
        names=('waiting','wrong_instance','registering','down','up','unknown','rejected','send_failed')
        row['sensor_pd']=dict(state=names[w[35]&255] if (w[35]&255)<len(names) else 'invalid',
                              detail=(w[35]>>8)&65535)
    if w[35]>>24==0x54 and slpi[0]==13 and w[35]&255==4:
        row['sensor_pd']=dict(state='up',detail=0x1fff)
    rpc = w[126]
    if rpc:
        phases = ('waiting','prepare','attach','init','next','open','register','listening','request','capabilities')
        phase = rpc & 31
        trial=(rpc>>25)&3
        row['rpc'] = dict(trial=trial,pd=2 if trial<2 else 0,slot_shift=8 if trial in (1,2) else 6,
                          prior_attach_retries=trial,phase=phases[phase] if phase<len(phases) else 'unknown',
                          dma_stage=(rpc>>8)&15,session=(rpc>>12)&15,bank=(rpc>>16)&255,
                          legacy=bool(rpc & (1<<24)),failed=bool(rpc & (1<<31)),
                          result=signed[127],hex_result='0x%08x'%w[127])
        if rpc & 128:
            if trial>2:
                raise ValueError('Invalid stock attach trial')
            row['rpc'].update(pd=2,slot_shift=6,control_slot=int(trial==0),tgid=101 if trial==2 else 1)
        if rpc & 64:
            cap=(rpc>>28)&7
            if trial>1 or cap>4 or (rpc & (1<<27) and not trial):
                raise ValueError('Invalid DMA diagnostics')
            row['rpc'].update(pd=0 if phase==9 else 2,slot_shift=6,control_slot=0,tgid=101,
                              attach_offset=2048 if trial else 640,
                              prior_attach_codes=(['0x8000040e' if rpc & (1<<27) else '0x80000600'] if trial else []))
            info=dict(status=('pending','ok','0x8000040e','0x80000600','other_error')[cap])
            if w[35]>>24==0x54:
                info.update(changed_words=(w[35]>>8)&255,nonzero_words=(w[35]>>16)&255)
                if not cap or info['nonzero_words']>info['changed_words']:
                    raise ValueError('Invalid DSP capability counts')
            row['rpc']['capabilities']=info
        elif rpc & (1<<30):
            # v12+ retains one decision bit per retired, retryable attach.
            mask=(rpc>>27)&7
            if mask>>trial:
                raise ValueError('Invalid attach history')
            row['rpc']['prior_attach_codes']=[
                '0x8000040e' if mask & (1<<i) else '0x80000600' for i in range(trial)]
        if rpc & 32:
            v=w[127]
            kind=(v>>12)&3
            if not rpc&64 or rpc>>31 or kind>2 or not v&4095 or v>>30:
                raise ValueError('Invalid reverse request diagnostics')
            row['reverse']=dict(calls=v&4095,module=('remotectl','apps_std','other')[kind],
                                method=(v>>14)&63,status=(v>>20)&255,
                                apps_std_open=bool(v&(1<<28)),read_data=bool(v&(1<<29)),
                                served_bytes_saturated=w[27]&65535,last_name_tag='%04x'%(w[27]>>16))
            row['rpc'].update(result=0,hex_result='0x00000000')
    row['controls'] = {name: ('found' if slpi[5] & (1<<i) else
                                 'empty' if slpi[4] & (1<<i) else 'pending')
                       for i,name in enumerate(('registry','resampler','timer'))}
    if reads or writes or w[125]:
        row['error'] = 'Unexpected UFS activity in RAM-only mode'
        return row
    link = (slpi[0] == 13 and slpi[3]&3 == 2 and slpi[11]&0xc001 == 0x4001
            and ssc[0] == 1 and 0 <= ssc[6] < w[119] and (ssc[6] >= 16 or w[96+ssc[6]] == 400))
    fresh = uptime > last.get('uptime',0) and w[2] > last.get('sequence',0)
    if fresh:
        last.update(uptime=uptime,sequence=w[2])
    for i,name in enumerate(NAMES):
        uid = int.from_bytes(raw[208+16*i:224+16*i],'little')
        row['suids'][name] = '%032x'%uid
        at = 68+7*i
        seq,lo,hi,meta = w[at:at+4]
        ticks,mid,n = lo | hi<<32, meta>>8, meta&255
        values = signed[at+4:at+7]
        if not (fresh and link and ssc[14] > 0 and uid and w[118]&ssc[12]&ssc[11]&(1<<i)
                and seq and not seq&1 and ticks > last.get(name,0) and n == (1 if i == 2 else 3)
                and (mid in (769,1031) if i==3 else mid==1025)):
            continue
        if (i==3 and values[0] not in (0,1)) or (i==2 and values[0]<0):
            continue
        last[name]=ticks
        sample = dict(sensor=name,sequence=seq,ticks=ticks,message_id=mid)
        if i == 3:
            sample.update(near=bool(values[0]),distance_raw=values[1],accuracy=values[2])
        else:
            sample['values_milli']=values[:n]
        row['samples'].append(sample)
    return row


def diagnostics(channel, path):
    state = {'time':now()}
    for key in ('sensor-state','kernel-ready','watchdog'):
        try:
            state[key]=channel.command('getvar:'+key)
        except (RuntimeError,OSError) as exc:
            state[key]=str(exc)
    try:
        channel.command('oem boot-log')
        raw=channel.read_back()
        path.with_suffix('.bin').write_bytes(raw)
        if raw[:8]==b'MBTRACE1':
            _,count,freq=struct.unpack_from('<3Q',raw)
            state.update(count=count,frequency=freq,events=[
                struct.unpack_from('<4Q',raw,32+32*(n%120)) for n in range(max(0,count-120), count)])
    except (RuntimeError,OSError) as exc:
        state['error']=str(exc)
    path.write_text(json.dumps(state,indent=2)+'\n')
    if not path.with_suffix('.efi.log').exists():
        try:
            channel.command('oem firmware-log')
            log=channel.read_back().decode('utf-16-le',errors='replace').split('\0')[0]
            path.with_suffix('.efi.log').write_text(log)
            print(log[-600:],flush=True)
        except (RuntimeError,OSError) as exc:
            print('EFI log:',exc,flush=True)
    print('USB',state.get('sensor-state'),state.get('kernel-ready'),state.get('watchdog'),state.get('events',[])[-2:],flush=True)


def collect(output, duration=20, interval=.05, once=False, timeout=50):
    output.parent.mkdir(exist_ok=True,parents=True)
    last, counts = {},dict.fromkeys(NAMES,0)
    result = dict(started=now(),output=str(output),records=0,counts=counts)
    deadline = time.monotonic()+timeout
    end = None
    diag = 0
    channel = None
    previous = None
    reverse_calls = 0
    burst_until = 0.0
    try:
        with output.open('x') as f:
            while time.monotonic() < (end or deadline):
                try:
                    if channel is None:
                        channel = RootUsb(timeout_ms=5000)
                    channel.command('oem sensors')
                    row = snapshot(channel.read_back(),last)
                except (OSError,RuntimeError) as exc:
                    result['last_usb_message'] = str(exc)
                    if channel and str(exc)=='sensor snapshot pending':
                        if time.monotonic() >= diag:
                            diagnostics(channel,output.with_suffix('.pending.json'))
                            diag=time.monotonic()+5
                    elif channel:
                        channel.close()
                        channel=None
                    time.sleep(.4 if channel else 1)
                    continue
                if end is None:
                    end=time.monotonic()+duration
                f.write(json.dumps(row)+'\n')
                f.flush()
                result['records']+=1
                if row.get('error'):
                    raise RuntimeError(row['error'])
                for sample in row['samples']:
                    counts[sample['sensor']]+=1
                status=(row['adsp'][0],row['slpi'][0],row['ssc'][6],row['ssc'][12],row['requested'],row['slpi'][2:6])
                if status != previous:
                    print(json.dumps(row),flush=True)
                    previous=status
                if once:
                    break
                # Catch short-lived attach variants during the first SSC round.
                # Keep normal pacing once the attempt has completed.
                rpc=row.get('rpc',{})
                attaching=(not row['lookup_round'] and not rpc.get('failed') and
                           rpc.get('phase','attach')=='attach')
                calls=row.get('reverse',{}).get('calls',0)
                if calls>reverse_calls:
                    reverse_calls=calls
                    burst_until=time.monotonic()+.5
                time.sleep(min(interval,.005) if attaching or time.monotonic()<burst_until else interval)
            if channel:
                diagnostics(channel,output.with_suffix('.diag.json'))
            result['status']='all-four' if all(counts.values()) else ('partial' if any(counts.values()) else 'no-samples')
            if not result['records']:
                result['status']='no-snapshot'
    finally:
        result['finished']=now()
        output.with_suffix('.summary.json').write_text(json.dumps(result,indent=2)+'\n')
        if channel:
            channel.close()
    return result
