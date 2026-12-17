"""Test native Apple diagnostics with simulated hosts, without touching USB."""
import io
import json
import os
import plistlib
import select
import signal
import subprocess
import sys
import tarfile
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

    @patch('marble_debug.query')
    def test_sleep_never_replays_or_switches_sessions(self, query):
        discovery = f'{UDID} (USB)\n{UDID} (Network)\n'
        verified = [plistlib.dumps(PROPS), PIDS, plistlib.dumps(PROPS)]
        with patch('subprocess.check_output', return_value=discovery), patch('sys.stdout', io.StringIO()):
            query.side_effect = [*verified, RuntimeError('disconnected')]
            with self.assertRaisesRegex(SystemExit, '应答'):
                debug.request_sleep(UDID, KERNEL, 8, 'auto')
            self.assertEqual(query.call_count, 4)
            self.assertEqual(query.call_args.args, ('idevicediagnostics', UDID, 'usb', 'sleep'))
            query.reset_mock()
            query.side_effect = [*verified[:2], plistlib.dumps(dict(PROPS, NativeBootSessionUUID='changed'))]
            with self.assertRaisesRegex(SystemExit, '会话'):
                debug.request_sleep(UDID, KERNEL, 8, 'usb')
            self.assertEqual(query.call_count, 3)
            query.side_effect = [*verified, b'Putting device into deep sleep mode.\n']
            debug.request_sleep(UDID, KERNEL, 8, 'wifi')
            self.assertEqual(query.call_args.args, ('idevicediagnostics', UDID, 'wifi', 'sleep'))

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
sys.stdout.write('ed:' + sys.argv[2] + ']\nmessage\n[discon')
sys.stdout.flush()
time.sleep(.02)
sys.stdout.write('nected:' + sys.argv[2] + ']\n')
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

    @patch('marble_debug.routes', return_value=['usb', 'wifi'])
    @patch('marble_debug.note')
    def test_recover_archive_after_disconnect(self, note, routes):
        archive = self.root / 'input.tar'
        with tarfile.open(archive, mode='w') as writer:
            entry = tarfile.TarInfo('dev.logarchive/test.tracev3')
            entry.size = 5
            writer.addfile(entry, io.BytesIO(b'hello'))
        tool = self.root / 'idevicesyslog'
        tool.write_text(f'#!{sys.executable}\n' + r'''
import sys
from pathlib import Path
assert sys.argv[1:3] == ['-u', '00008020-1234567890ABCDEF']
assert sys.argv[-6:] == ['--age-limit', '120', '--size-limit', '33554432', 'archive', '-']
data = Path(__file__).with_name('input.tar').read_bytes()
# Simulate the client reporting success after a partial transfer.
sys.stdout.buffer.write(data if '-n' in sys.argv else data[:1536])
''')
        tool.chmod(0o700)
        output = self.root / 'saved.tar'
        with patch.dict(os.environ, PATH=str(self.root)), patch('sys.stdout', io.StringIO()):
            debug.archive_logs(UDID, 'auto', 120, output)
            self.assertEqual(output.read_bytes(), archive.read_bytes())
            self.assertEqual(output.stat().st_mode & 0o077, 0)
            self.assertTrue(any('usb' in call.args[0] for call in note.call_args_list))
            with self.assertRaisesRegex(SystemExit, '已存在'):
                debug.archive_logs(UDID, 'auto', 120, output)
            routes.return_value = ['usb']
            with self.assertRaisesRegex(SystemExit, '结束标记'):
                debug.archive_logs(UDID, 'usb', 120, self.root / 'broken.tar')
            self.assertEqual(set(self.root.iterdir()), {output, archive, tool, self.root / 'stage'})
            with patch('marble_debug.ARCHIVE_LIMIT', 512), self.assertRaisesRegex(SystemExit, '上限'):
                debug.archive_logs(UDID, 'usb', 120, self.root / 'huge.tar')

    def test_terminal_close_releases_the_subscription(self):
        tools = {'idevice_id': f'print("{UDID} (USB)")',
                 'idevicesyslog': f'''import os, time
print('[connected:{UDID}]')
print(os.getpid(), flush=True)
time.sleep(10)'''}
        for name, source in tools.items():
            tool = self.root / name
            tool.write_text(f'#!{sys.executable}\n' + source)
            tool.chmod(0o700)
        command = [sys.executable, '-c',
                   'import marble, pathlib; marble.WORKSPACE = marble.INPUTS = pathlib.Path.cwd(); marble.main()',
                   'debug', 'follow', '--seconds', '6']
        env = dict(os.environ, PATH=str(self.root), PYTHONPATH=str(marble.SCRIPTS))
        for sig in (signal.SIGHUP, signal.SIGTERM):
            with subprocess.Popen(command, cwd=self.root, env=env, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL) as parent:
                try:
                    self.assertTrue(select.select([parent.stdout], [], [], 5)[0])
                    subscriber = int(parent.stdout.readline())
                    parent.send_signal(sig)
                    self.assertEqual(parent.wait(timeout=3), 128 + sig)
                    with self.assertRaises(ProcessLookupError):
                        os.kill(subscriber, 0)
                finally:
                    if parent.poll() is None:
                        parent.kill()

    def test_invalid_archive(self):
        for content in [b'', bytes(2048), b'bad data' * 512, b'incomplete']:
            file = io.BytesIO(content)
            file.seek(0, 2)
            with self.assertRaises(ValueError):
                debug.validate_archive(file)


if __name__ == '__main__':
    unittest.main()
