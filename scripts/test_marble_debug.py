"""Test native Apple diagnostics with simulated hosts, without touching USB."""
import io
import json
import os
import plistlib
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch
from uuid import UUID

import marble
import marble_debug as debug
from build_ios18_arm64e import write_adt

UDID = '00008020-1234567890ABCDEF'
KERNEL = UUID('e2e0f073-ad1a-477f-9682-bdd7f4828d95')
PROPS = dict(NativeKernelUUID=str(KERNEL), NativeCPUCount=8, NativeUSBStage=12,
             NativeBootSessionUUID='548AC372-E109-4D23-AC02-286C12604ED5')
PIDS = b'17 SpringBoard\n99 backboardd\n'


class AppleDebug(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.adt = self.root / 'stage/EFI/UniXNU/Payloads/kernel.macho.adt'
        self.adt.parent.mkdir(parents=True)
        self.adt.write_bytes(write_adt(({}, [({'name': b'chosen\0', 'chip-id': (0x8020).to_bytes(4, 'little'),
                                              'unique-chip-id': (0x1234567890abcdef).to_bytes(8, 'little')}, [])])))

    def test_discovery_is_bound_to_the_board(self):
        self.assertEqual(debug.board_udid(self.root), UDID)
        self.adt.write_bytes(write_adt(({}, [])))
        with self.assertRaises(ValueError):
            debug.board_udid(self.root)
        with patch('subprocess.check_output', return_value=f'other (USB)\n{UDID} (Network)\n'):
            self.assertEqual(debug.routes(UDID), ['wifi'])
            self.assertEqual(debug.routes(UDID, 'usb'), [])
        with patch('subprocess.check_output', return_value=f'{UDID} (Network)\n{UDID} (USB)\n'):
            self.assertEqual(debug.routes(UDID), ['usb', 'wifi'])
        self.assertEqual(debug.target('idevicesyslog', UDID, 'wifi'), ['idevicesyslog', '-u', UDID, '-n'])

    @patch('marble_debug.routes', return_value=['usb', 'wifi'])
    @patch('marble_debug.query')
    def test_native_verification(self, query, routes):
        def props(**extra):
            return plistlib.dumps({'IORegistry': [dict(PROPS, **extra)]})
        query.side_effect = [RuntimeError('usb'), props(), PIDS, props()]
        self.assertIsNone(debug.check_native(UDID, KERNEL, 8))
        self.assertEqual(query.call_args.args[2], 'wifi')
        query.side_effect = [props(NativeKernelUUID=str(UUID(int=2)))]
        with self.assertRaisesRegex(SystemExit, '内核'):
            debug.check_native(UDID, KERNEL, 8)
        query.side_effect = [props(NativeCPUCount=7)]
        self.assertIn('核心', debug.check_native(UDID, KERNEL, 8))
        query.side_effect = [props(), b'5 SpringBoard\n6 backboardd.tmp\n']
        self.assertIn('backboardd', debug.check_native(UDID, KERNEL, 8))
        query.side_effect = [props(), PIDS, props(NativeBootSessionUUID=str(UUID(int=3)))]
        self.assertIn('会话', debug.check_native(UDID, KERNEL, 8))
        query.side_effect = [b'not a plist', plistlib.dumps({})]
        self.assertIn('usb-drd0', debug.check_native(UDID, KERNEL, 8))

    def test_native_check_never_uses_rootstage(self):
        final = self.root / 'final'
        slot = final / 'trial'
        slot.mkdir(parents=True)
        manifest = slot / marble.REPORT
        manifest.write_text(json.dumps(dict(usb_owner='kernel', enabled_cpu_affinities=list(range(8)))))
        with patch.multiple(marble, ROOT=self.root, INPUTS=self.root, FINAL=final), \
                patch('marble.kernel_identity', return_value=(123, KERNEL)), \
                patch('marble.fastboot_devices', side_effect=AssertionError()), \
                patch('marble_debug.check_native', side_effect=['pending', None]) as check:
            with self.assertRaisesRegex(SystemExit, 'pending'):
                marble.check_boot(slot)
            self.assertFalse((self.root / 'current').exists())
            marble.check_boot(slot)
            check.assert_called_with(UDID, KERNEL, 8)
            self.assertEqual((self.root / 'current').resolve(), slot)
            self.assertIn('SpringBoard', json.loads(manifest.read_text())['result'])

    @patch('marble_debug.note')
    def test_follow_uses_one_subscription_at_a_time(self, note):
        events = []
        def receive(_, route, kernel, deadline, output):
            events.append(route)
            if len(events) == 3:
                raise KeyboardInterrupt()
            return route == 'wifi'
        with patch('marble_debug.routes', side_effect=[['usb', 'wifi'], ['usb']]), \
                patch('marble_debug.stream', side_effect=receive), patch('time.sleep'):
            with self.assertRaises(KeyboardInterrupt):
                debug.follow(UDID, 'auto', True, 0)
        self.assertEqual(events, ['usb', 'wifi', 'usb'])
        self.assertTrue(any('中断' in call.args[0] for call in note.call_args_list))

    @patch('marble_debug.note')
    def test_real_pipe_and_bounded_cleanup(self, note):
        tool = self.root / 'idevicesyslog'
        tool.write_text(f'#!{sys.executable}\n' + r'''
import os, sys, time
assert sys.argv[1:] == ['-u', '00008020-1234567890ABCDEF', '-n', '-x', '--no-colors', '-k']
if os.getenv('STALLED'):
    time.sleep(30)
sys.stdout.write('[connect')
sys.stdout.flush()
time.sleep(.02)
sys.stdout.write('ed:' + sys.argv[2] + ']\nmessage\n')
''')
        tool.chmod(0o700)
        with patch.dict(os.environ, PATH=str(self.root)):
            capture = io.BytesIO()
            self.assertTrue(debug.stream(UDID, 'wifi', True, time.monotonic()+2, capture))
            self.assertEqual(capture.getvalue(), b'message\n')
            os.environ['STALLED'] = 'yes'
            start = time.monotonic()
            self.assertFalse(debug.stream(UDID, 'wifi', True, start+.2, capture))
            self.assertLess(time.monotonic()-start, 2)


if __name__ == '__main__':
    unittest.main()
