"""Check stock placement and malformed-image rejection without accessing a device."""
from pathlib import Path
import argparse
import shutil
import struct
import subprocess
import sys
import tempfile

scripts=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(scripts))
from prepare_slpi_firmware import join
pkg=scripts.parent/'package'
parser=argparse.ArgumentParser()
parser.add_argument('stock',type=Path)
args=parser.parse_args()
with tempfile.TemporaryDirectory(prefix='marble-slpi-') as tmp:
    path=Path(tmp)
    for p in args.stock.glob('slpi2.*'):
        shutil.copyfile(p,path/p.name)
    data, info=join(path,args.stock)
    assert info['reference_compared'] and info['loads']==22
    (path/'image').write_bytes(data)
    cmd=['xcrun','clang','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
         '-fno-sanitize-recover=all','-I',str(pkg),str(pkg/'tests/slpi_firmware.c'),
         str(pkg/'QcomMdt.c'),'-o',str(path/'test')]
    subprocess.run(cmd,check=True)
    subprocess.run([path/'test',path/'image',path/'slpi2.mdt'],check=True)
    def reject(name,contents):
        f=path/name
        old=f.read_bytes()
        try:
            f.write_bytes(contents)
            try:join(path)
            except ValueError:return
            raise AssertionError('bad image accepted: '+name)
        finally:f.write_bytes(old)
    reject('slpi2.b23',bytes((path/'slpi2.b23').stat().st_size))
    reject('slpi2.b02',bytes(8))
    reject('slpi2.mdt',bytes(52))
    for off,val in ((42,0),(44,65),(52+32+12,0x87fff000),(52+32+16,0xffffffff),
                    (52+32+24,5),(52+32*22+20,0xfffffff)):
        blob=bytearray((path/'slpi2.mdt').read_bytes())
        struct.pack_into('<H' if off<52 else '<I',blob,off,val)
        reject('slpi2.mdt',blob)
    print('PASS malformed headers, wrong hash piece, short piece, load range and flags')
