"""Offline tests for 24B119 packaging and preserved Data limits."""
import hashlib
from pathlib import Path
import struct
import tempfile
import tomllib
import unittest
from unittest.mock import patch

from install_ios27 import Recovery, manifest, MIB
from marble_ios27 import display_ready, panel_rate, policy
from ios27_target import PROFILE
from build_ios27_native_metal import replace_driver, RETIRED
from pack_ios27 import graphics_args, storage_manifest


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

        auto = dict(report, hold_rootstage=False, panel_hz=120)
        free = dict(blobs)
        del free['root.stage']
        free['root.panelhz'] = struct.pack('<I', 120)
        policy(auto, free, cpus, args + ' vsync=120 vsync-fixed=1')
        with self.assertRaises(ValueError):
            policy(auto, free, cpus, args + ' vsync=60 vsync-fixed=1')
        with self.assertRaises(ValueError):
            policy(auto, blobs, cpus, args + ' vsync=120 vsync-fixed=1')

    def test_panel_counter_wrap(self):
        self.assertEqual(panel_rate([0xffff0000, 19200000, 2, 1, 0xfffffffe],
                                    [19200000-65536, 19200000, 2, 1, 118]), 120)
        with self.assertRaises(ValueError):
            panel_rate([0, 1, 2, 1, 3], [0, 1, 2, 1, 4])

    def test_daily_boot_profile(self):
        tokens = tomllib.loads((PROFILE/'board.toml').read_text())['payload']['kernel_args']
        args = {token.partition('=')[0]: token.partition('=')[2] for token in tokens}
        self.assertEqual(len(tokens), len(args))
        self.assertFalse({'-v','serial','early_console','diag','debug','gpu-preempt'} & args.keys())
        for key, value in [('vsync', '120'), ('vsync-fixed', '1'), ('dpu-scanout', '3'),
                           ('sheng-gpu-preempt', '2'), ('gpu-trace', '0'), ('armcpu-edge', '1')]:
            self.assertEqual(args[key], value)
        self.assertLess(len(' '.join(tokens) + ' marble-sleep=1'), 1000)

    def test_shared_graphics_arguments(self):
        tokens = tomllib.loads((PROFILE/'board.toml').read_text())['payload']['kernel_args']
        args = graphics_args(tokens, True)
        for token in ('sheng-fb-gpu=1', 'sheng-vsync=120', 'sheng-vsync-fixed=1',
                      'sheng-dpu-scanout=3', 'sheng-early-retire=0', 'sheng-gpu-preempt=2',
                      'gpu-ttbr=2', 'gpu-trace=0', 'sheng-gpu-addon=1'):
            self.assertIn(token, args)
        self.assertNotIn('vsync=120', args)
        self.assertLess(len(' '.join(args) + ' marble-sleep=1'), 1024)
        self.assertEqual(graphics_args(tokens, False), tokens)

    def test_shared_graphics_requires_scaled_direct_frames(self):
        runtime = dict(files=721, abi='submit-manifest')
        counters = dict(presented=0, direct=4, scaler_active=True, submissions=12,
                        retirements=3, gpu_failures=0, ui_exits=0, addon_files=721,
                        manifest_submissions=9, manifest_errors=0, scaled_latches=3,
                        io_coherent=1, owned_coherent=1)
        self.assertTrue(display_ready(counters, runtime))
        for key in ('manifest_submissions', 'scaled_latches', 'scaler_active', 'io_coherent', 'owned_coherent'):
            self.assertFalse(display_ready(dict(counters, **{key: 0}), runtime))
        with self.assertRaises(SystemExit):
            display_ready(dict(counters, manifest_errors=1), runtime)
        self.assertFalse(display_ready(dict(counters, presented=10, direct=0), runtime))

    def test_native_metal_requires_completed_frames(self):
        runtime = dict(files=720)
        counters = dict(presented=4, submissions=12, retirements=3, gpu_failures=0,
                        ui_exits=0, addon_files=720)
        self.assertTrue(display_ready(counters, runtime))
        self.assertTrue(display_ready(dict(counters, presented=0, direct=4), runtime))
        for key in ('presented', 'submissions', 'retirements'):
            self.assertFalse(display_ready(dict(counters, **{key: 0}), runtime))
        for key in ('gpu_failures', 'ui_exits', 'addon_files'):
            with self.assertRaises(SystemExit):
                display_ready(dict(counters, **{key: 1}), runtime)

    def test_native_metal_preserves_other_owner_entries(self):
        kept = b'k'*20 + bytes([2, 1, 0, 0])
        old = b''.join(key + bytes([2, 0, 0, 0]) for key in RETIRED)
        cache = struct.pack('<I16sI', 2, bytes(16), 3) + kept + old
        new = replace_driver(cache, '12'*20)
        self.assertEqual(struct.unpack_from('<I', new, 20)[0], 2)
        self.assertEqual(new[24:], bytes.fromhex('12'*20) + bytes([2, 0, 0, 0]) + kept)
        for bad in (cache[:-1], new):
            with self.assertRaises(ValueError):
                replace_driver(bad, '12'*20)
