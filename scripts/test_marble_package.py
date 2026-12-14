"""Check package integrity and delta decisions without a device or an SDK."""
import gzip
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

import marble
import marble_package as pkg
from build_ios18_native_metal import pack_addon


def image(blobs):
    body = b''.join(struct.pack('<16sII', name, len(data), 0) + data + bytes(-len(data) % 16)
                    for name, data in blobs) + bytes(24)
    raw = struct.pack('<4sI', b'XNUP', len(body)) + body
    kernel = gzip.compress(raw) + bytes.fromhex('d00dfeed')
    head = bytearray(4096)
    struct.pack_into('<8s4I', head, 0, b'ANDROID!', len(kernel), 0, 0, 1584)
    struct.pack_into('<I', head, 40, 4)
    return head + kernel + bytes(-len(kernel) % 4096)


class Verify(unittest.TestCase):
    def test_unpack(self):
        blob = (b'loader.efi', b'EFI')
        valid = image([blob, (b'root.usb', b'1')])
        self.assertEqual(pkg.payload(valid), {'loader.efi': b'EFI', 'root.usb': b'1'})
        damaged = valid.copy()
        damaged[4096] ^= 0x80
        for invalid in (valid[:100], valid[:-1], damaged, image([blob, blob]), image([])):
            with self.assertRaises(ValueError):
                pkg.payload(invalid)

    def test_trust_module(self):
        data = struct.pack('<III', 2, 12, 16) + b'origowner'
        expected = pkg.digest(b'owner')
        pkg.check_trust_cache(data, expected)
        for bad in (data[:-1], bytes(4), data[:8], struct.pack('<III', 2, 1, 16) + data[12:]):
            with self.assertRaises(ValueError):
                pkg.check_trust_cache(bad, expected)

    def test_owner(self):
        cpus = list(range(0, 0x800, 0x100))
        report = dict(usb_owner='kernel', rootstage_hold=False, enabled_cpu_affinities=cpus,
                      firmware_usb_affinity=None, resident_usb=False, runtime_usb_mode=1)
        blobs = {'root.usb': b'1', 'root.storage': b'1', 'root.nativeusb': b'1'}
        args = 'cpus=8 rootstage-runtime-usb=1 marble-native-services=1'
        pkg.check_policy(report, blobs, cpus, args)
        for bad in (args + ' cpus=7', args.replace('usb=1', 'usb=3'), args.replace('services=1', '')):
            with self.assertRaises(ValueError):
                pkg.check_policy(report, blobs, cpus, bad)
        with self.assertRaises(ValueError):
            pkg.check_policy(report, blobs, cpus[:-1], args)
        del blobs['root.nativeusb']
        with self.assertRaises(ValueError):
            pkg.check_policy(report, blobs, cpus, args)
        report.update(usb_owner='firmware', firmware_usb_affinity=0x100, runtime_usb_mode=3,
                      resident_usb=True, enabled_cpu_affinities=pkg.XNU_AFFINITIES)
        pkg.check_policy(report, blobs, pkg.XNU_AFFINITIES, 'cpus=7 rootstage-runtime-usb=3 marble-native-services=0')

    def test_comparison_accounts_for_modes_and_removals(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'addon'
            same = ('shared', 0o644, b'large')
            pack_addon([same, ('tool', 0o644, b'ab'), ('old', 0o644, b'c')], path)
            previous = pkg.inventory(path)
            pack_addon([same, ('tool', 0o755, b'ab'), ('new', 0o644, b'changed')], path)
            self.assertEqual(pkg.compare(previous, pkg.inventory(path)),
                             dict(reusable_files=1, changed_or_new=['new', 'tool'],
                                  removed=['old'], changed_uncompressed_bytes=9))
            pack_addon([same, same], path)
            with self.assertRaisesRegex(ValueError, '重复'):
                pkg.inventory(path)

    @patch('marble.bootloader', side_effect=AssertionError('must not contact phone'))
    def test_hash_failure_before_reboot(self, _):
        with tempfile.TemporaryDirectory() as folder:
            slot = Path(folder)
            (slot / marble.IMAGE).write_bytes(b'damaged')
            (slot / marble.REPORT).write_text(json.dumps(dict(boot_sha256=pkg.digest(b'original'))))
            with self.assertRaisesRegex(SystemExit, '摘要'):
                marble.boot(slot)


if __name__ == '__main__':
    unittest.main()
