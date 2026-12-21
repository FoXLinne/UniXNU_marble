#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host-only checks for opt-in boot policy and the Mav23 handoff."""
import hashlib
from pathlib import Path
import re
import struct
import unittest
from unittest.mock import patch

import ios27_cellular as radio


BASE = 'marble-audio=2 marble-haptics=2 sheng-disable-jobs=com.apple.CommCenter,com.apple.locationd'
ENABLED = BASE + ' marble-modem=1 marble-ipa-stage=98 marble-online=1'
RUNTIME = {'cellular': {'cdhash': 'a' * 40}}
SYMBOLS = '_marble_modem_start\n_marble_voice_demand\n_native_xigua_ioa2\n'


def manifest():
    blob = bytearray(4096)
    struct.pack_into('<8sII', blob, 0, b'SHNGROOT', 1, 3)
    blob[-32:] = hashlib.sha256(blob[:-32]).digest()
    return bytes(blob)


class RadioTest(unittest.TestCase):
    def test_voice_diagnostic_controls_stay_unregistered(self):
        source = Path(__file__).resolve().parents[1] / 'package' / 'MarbleCellularService.inc'
        registrations = re.findall(r'sysctl_register_oid\s*\(\s*&sysctl__kern_(\w+)', source.read_text())
        self.assertCountEqual(registrations, ['marble_cellular', 'marble_cellular_report'])

    def test_offline_build_is_unchanged(self):
        self.assertEqual(radio.boot_arguments(BASE, {}, None, None), BASE)

    def test_partial_or_persistent_setup_is_refused(self):
        for args, runtime, limit in ((BASE, RUNTIME, 1), (ENABLED, {}, 1),
                                     (ENABLED, RUNTIME, None),
                                     (ENABLED.replace('stage=98', 'stage=36'), RUNTIME, 1),
                                     (ENABLED.replace('online=1', 'online=0'), RUNTIME, 1)):
            with self.subTest(args=args, limit=limit), self.assertRaises(ValueError):
                radio.boot_arguments(args, runtime, 'kernel', limit)

    @patch('ios27_cellular.subprocess.check_output', return_value=SYMBOLS)
    def test_only_commcenter_is_reenabled(self, nm):
        self.assertEqual(radio.boot_arguments(ENABLED, RUNTIME, 'kernel', 1),
                         ENABLED.replace('com.apple.CommCenter,', ''))
        nm.return_value = SYMBOLS.replace('_marble_voice_demand', '')
        with self.assertRaises(ValueError):
            radio.boot_arguments(ENABLED, RUNTIME, 'kernel', 1)

    def test_device_tree_and_duplicate_guard(self):
        tree, product, chosen = ({}, []), {}, {'unique-chip-id': b'unchanged'}
        radio.add_baseband(tree, product, chosen, manifest())
        self.assertEqual(chosen['unique-chip-id'], b'unchanged')
        self.assertEqual(chosen['marble-trial-shngroot'], manifest())
        self.assertEqual(len(chosen['boot-manifest-hash']), 48)
        self.assertEqual(product['baseband-chipset'], b'mav23\0')
        self.assertEqual(tree[1][0][0]['compatible'], b'baseband,mav23\0')
        with self.assertRaises(ValueError):
            radio.add_baseband(tree, product, chosen, manifest())

    def test_bad_manifest_is_rejected_before_mutation(self):
        blob = manifest()
        for bad in (blob[:-1], bytes(4096), blob[:100] + b'x' + blob[101:]):
            tree, product, chosen = ({}, []), {}, {}
            with self.assertRaises(ValueError):
                radio.add_baseband(tree, product, chosen, bad)
            self.assertFalse(tree[1] or product or chosen)


if __name__ == '__main__':
    unittest.main()
