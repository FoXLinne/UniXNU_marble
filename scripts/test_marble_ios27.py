"""Offline tests for 24B119 packaging and preserved Data limits."""
import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from install_ios27 import Recovery, manifest, MIB
from marble_ios27 import policy
from pack_ios27 import storage_manifest


class TestMarble27(unittest.TestCase):
    def test_manifest_alignment_and_integrity(self):
        images = [dict(name=name, raw_bytes=4096, sha256=hashlib.sha256(name.encode()).hexdigest())
                  for name in ('OS', 'SystemOS', 'KernelSeed')]
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            self.assertEqual(storage_manifest(images, folder), 4*MIB)
            self.assertEqual([item['offset'] for item in images], [MIB,2*MIB,3*MIB])
            raw = bytearray(manifest((folder/'root_manifest.bin').read_bytes()))
            raw[280] ^= 1
            with self.assertRaises(ValueError):
                manifest(raw)

    def test_reject_before_transfer(self):
        recovery = Recovery.__new__(Recovery)
        for at, length in ((-4096,4096), (1,4096), (0,1), (4*MIB,4096), (8*MIB,4096)):
            with self.subTest(at=at), self.assertRaises(ValueError):
                recovery.write(at, bytes(length), 8*MIB)

    @patch('marble_ios27.storage', return_value=dict(data_logical_bytes=240 << 30, data_volume_uuid='volume'))
    def test_resident_usb_and_data(self, _):
        cpus = [0,512,768,1024,1280,1536,1792]
        report = dict(target='ios-27.2-24B119', usb_owner='firmware-resident',
                      resident_usb_affinity=256, hold_rootstage=True, enabled_cpu_affinities=cpus,
                      data_logical_bytes=240 << 30, data_uuid='volume')
        blobs = dict.fromkeys(('root.stage','root.gicawake','root.usb','root.storage'), b'1')
        args = 'rootstage-runtime-usb=3'
        policy(report, blobs, cpus, args)
        with self.assertRaises(ValueError):
            policy(dict(report, data_logical_bytes=64 << 30), blobs, cpus, args)
        with self.assertRaises(ValueError):
            policy(report, blobs, sorted(cpus+[256]), args)
        with self.assertRaises(ValueError):
            policy(report, {**blobs, 'root.nativeusb':b'1'}, cpus, args)
