"""Build the three Marble RAW10 single-stream profiles from pinned vendor data."""
import hashlib
import json
import struct
from pathlib import Path
from marble_camera_receiver import MODULE_SHA, require

MODES_SHA = '9356776e4e7747c98f946d59e77ccb03c044359eee32d7421d84ba1e55179bf5'


def generate(modes, module):
    require(hashlib.sha256(modes).hexdigest() == MODES_SHA, 'unknown sensor manifest')
    require(hashlib.sha256(module).hexdigest() == MODULE_SHA, 'unknown camera.ko')
    data = memoryview(module)[0x163bb0:]
    manifest = json.loads(modes)
    lines = ['// Generated from the matching Marble vendor image.']
    def emit(name, b):
        lines.append('static const uint8_t '+name+'[]={' + ','.join(map(str,b)) + '};')
    for slot, (mode, w, h, phy) in enumerate(((5,1920,1080,2),(2,2304,1296,3),(2,1640,928,0))):
        x = manifest[slot]
        s = x['sensor']
        m = x['modes'][mode]
        require(s['slot']==slot and s['addr_bytes']==2 and m['streams']==[
            dict(vc=0,data_type=43,bits=10,width=w,height=h)], 'unexpected RAW10 mode')
        three = slot==0
        require(m['phy']==('C-PHY' if three else 'D-PHY') and
                m['lanes']==(3 if three else 4) and
                m['lane_assign']==(0x210 if three else 0x3210), 'unexpected wiring')
        for name, seq in [('init',x['init']+m['settings']),('start',x['start']),('stop',x['stop'])]:
            buf = bytearray()
            for row in seq:
                op,reg,width,delay,vals = (row[k] for k in ('op','address','width','delay_us','values'))
                require(width in (1,2) and ((op==0 and len(vals)==1) or
                    (op==1 and reg==0x6f12 and slot==1 and len(vals)==1398) or
                    (op==4 and slot==1 and name=='stop' and reg==5 and vals==[255])), 'unsupported operation')
                require(name!='init' or reg!=0x100, 'unexpected stream command')
                buf.extend(struct.pack('>BBHHH',op,width,reg,len(vals),delay))
                buf.extend(b''.join(v.to_bytes(width,'big') for v in vals))
            emit('module%d%s'%(slot,name),buf)
        def rows(at,n):
            return struct.iter_unpack('<4I',data[at:at+16*n])
        buf = bytearray()
        lane_mask = 0x2a if three else 0xd5
        def add(r,v,t):
            require(r<0x2000 and not r%4 and t<=255 and v<=255,'unsafe PHY record')
            buf.extend(struct.pack('<HBB',r,v,t))
        for r,v,t,k in rows(0x8e430,4):
            require(k in (0,1),'bad common PHY type')
            add(r,lane_mask if k else v,t)
        if three:
            # PHY2 is v2.1.3-m16t on Marble. cam_csiphy_config_dev calls
            # cphy_data_rate_config (0x1261a8) between common and trio setup.
            # Use the first matching vendor row without an RF override.
            rate = m['output_pixel_clock_hz'] * 10 // m['lanes']
            table = 0xc1550
            require(rate == 3840000000 and struct.unpack_from('<I',data,table)[0] == 26,
                    'unexpected M16T rate table')
            for index in range(26):
                base = table + 8 + index*1480
                variants,variant,limit,count = struct.unpack_from('<IIQQ',data,base)
                if rate <= limit:
                    break
            require((index,variants,variant,limit,count)==(12,2,0,3876000000,9),
                    'unexpected C-PHY rate profile')
            for lane,bit in enumerate((2,8,32)):
                block = base + 24 + lane*484
                require(struct.unpack_from('<I',data,block)[0]==bit,'unexpected trio')
                for r,v,t,k in rows(block+4,count):
                    if k==4 and r==0x108c and lane<2:
                        continue
                    require(k==0 and t==0 and
                            (r-0x400*lane in (0x270,0x274,0x278,0x288,0x28c,0x26c,0x290,0x214)
                             or (lane==2 and r==0x108c and v==0)), 'unexpected C-PHY delta')
                    add(r,v,t)
            require(len(buf)==116,'expected 25 C-PHY adjustments')
        for i in range(3 if three else 5):
            start = (0x91450 if three else 0x8f510 if phy==3 else 0x8e570)+800*i
            for r,v,t,k in rows(start,28 if three else 23):
                if k in (4,7):
                    continue
                require(k in (0,2,3),'bad PHY operation')
                add(r,{2:m['settle_time_ns'],3:0}.get(k,v),t)
        require(len(buf)==(452 if three else 364),'bad PHY table length')
        emit('module%dphy'%slot,buf)
    return '\n'.join(lines)+'\n'


if __name__ == '__main__':
    import sys
    print(generate(*(Path(p).read_bytes() for p in sys.argv[1:])),end='')
