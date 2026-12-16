"""Exercise the package lifecycle in a temporary directory, without USB."""
import hashlib
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import marble
from clean_workspace import reserve_slot


class Packages(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.final = self.root / 'final'
        self.final.mkdir()
        profile = marble.DEVICE / 'profiles/marble-storage-22H384.json'
        info = json.loads(profile.read_text())
        self.board = dict(data_uuid=info['data_volume_uuid'], data_logical_bytes=info['data_logical_bytes'],
                          storage_profile_sha256=hashlib.sha256(profile.read_bytes()).hexdigest())
        (self.root / 'board.json').write_text(json.dumps(self.board))
        paths = patch.multiple(marble, ROOT=self.root, FINAL=self.final, INPUTS=self.root)
        paths.start()
        self.addCleanup(paths.stop)

    def slot(self, name):
        slot = self.final / name
        slot.mkdir()
        for f in [marble.IMAGE, marble.REPORT, 'kernel.macho', 'kernel.layout.json']:
            (slot / f).touch()
        (slot / marble.REPORT).write_text(json.dumps(self.board))
        return slot

    @patch('marble.bootloader', side_effect=AssertionError('must not reboot'))
    def test_data_migration(self, _):
        old = self.slot('old')
        profile = marble.DEVICE / 'profiles/marble-storage-22H384-240g.json'
        board = dict(self.board, data_logical_bytes=240 << 30)
        with self.assertRaises(SystemExit):
            marble.storage_profile(board)
        board['storage_profile_sha256'] = hashlib.sha256(profile.read_bytes()).hexdigest()
        self.assertEqual(marble.storage_profile(board), profile)
        (self.root / 'board.json').write_text(json.dumps(board))
        with self.assertRaisesRegex(SystemExit, 'Data 配置冲突'):
            marble.boot(old)

    @patch('marble.point')
    @patch('marble.subprocess.run')
    @patch('marble.bootloader', return_value='target')
    def test_boot_existing_image_without_build_profile(self, loader, run, point):
        slot = self.slot('existing')
        path = self.root / 'board.json'
        path.write_text(json.dumps(dict(self.board, storage_profile_sha256='changed',
                                        data_uuid=self.board['data_uuid'].lower())))
        marble.boot(slot)
        path.unlink()
        marble.boot(slot)
        self.assertEqual(run.call_count, 2)
        path.write_text(json.dumps(dict(self.board, data_uuid='other')))
        with self.assertRaisesRegex(SystemExit, 'Data 配置冲突'):
            marble.boot(slot)
        self.assertEqual(loader.call_count, 2)

    def test_rotation(self):
        slots = [self.slot(str(i)) for i in range(8)]
        for key, slot in zip(marble.LINKS, slots):
            marble.point(key, slot)
        (slots[3] / 'notes').touch()
        reserve_slot(self.root)
        self.assertEqual(len(list(self.final.iterdir())), 7)
        self.assertTrue(all(p.is_dir() for p in slots[:4]))
        self.assertEqual(marble.select('current'), slots[0])
        self.assertEqual(marble.select('latest'), slots[1])
        self.assertEqual(marble.select('last-boot'), slots[2])

    def test_unknown_files_and_paths(self):
        for i in range(8):
            (self.slot(str(i)) / 'manual').touch()
        with self.assertRaises(SystemExit):
            reserve_slot(self.root)
        with self.assertRaises(SystemExit):
            marble.select('../current')
        self.assertEqual(len(list(self.final.iterdir())), 8)

    @patch('marble.time.sleep')
    @patch('marble.fastboot_devices', side_effect=[['a'], [], ['marble'], ['marble'], ['marble']])
    @patch('marble.inspect', side_effect=['等待内核就绪', '等待界面', None])
    def test_wait_for_live_kernel(self, inspect, devices, sleep):
        slot = self.slot('new')
        marble.point('last-boot', slot)
        marble.check_boot(slot)
        self.assertEqual(inspect.call_count, 3)
        self.assertEqual(sleep.call_count, 4)

    @patch('marble.fastboot_devices', return_value=['marble'])
    @patch('marble.inspect', side_effect=SystemExit('UUID mismatch'))
    def test_mismatch_stops_check(self, inspect, devices):
        slot = self.slot('new')
        marble.point('last-boot', slot)
        with self.assertRaisesRegex(SystemExit, 'UUID mismatch'):
            marble.check_boot(slot)
        inspect.assert_called_once_with(slot)

    @patch('marble.subprocess.run')
    @patch('marble.subprocess.check_output')
    def test_temporary_boot(self, output, run):
        old, new = self.slot('old'), self.slot('new')
        marble.point('current', old)
        output.side_effect = ['a fastboot\nb fastboot', 'a fastboot', 'product: other']
        for _ in range(2):
            with self.assertRaises(SystemExit):
                marble.boot(new)
        run.assert_not_called()
        output.side_effect = ['a fastboot', 'product: marble', 'is-userspace: no'] * 2
        run.side_effect = [subprocess.CalledProcessError(1, 'fastboot'), None]
        with self.assertRaises(subprocess.CalledProcessError):
            marble.boot(new)
        self.assertFalse((self.root / 'last-boot').exists())
        marble.boot(new)
        self.assertEqual(run.call_args.args[0], ['fastboot', '-s', 'a', 'boot', new / marble.IMAGE])
        self.assertEqual(marble.select('last-boot'), new)
        self.assertEqual(marble.select('current'), old)

    @patch('marble.subprocess.run')
    @patch('marble.subprocess.check_output')
    def test_reject_userspace_and_unknown_fastboot(self, output, run):
        slot = self.slot('new')
        for answer in ('is-userspace: yes', 'is-userspace: unknown'):
            output.side_effect = ['a fastboot', 'product: marble', answer]
            with self.assertRaisesRegex(SystemExit, 'fastbootd'):
                marble.boot(slot)
        with self.assertRaises(SystemExit):
            marble.boot(slot, 'marble')
        run.assert_not_called()
        self.assertFalse((self.root / 'last-boot').exists())

    @patch('marble.time.sleep')
    @patch('marble.fastboot_devices', side_effect=[['marble'], [], ['other'], ['other', 'target'], ['target']])
    @patch('marble.fastboot_var', side_effect=[subprocess.TimeoutExpired('fastboot', 4), 'marble', 'no'])
    @patch('marble.subprocess.run', side_effect=subprocess.TimeoutExpired('fastboot', 60))
    def test_wait_for_serial_never_resends_image(self, run, getvar, devices, sleep):
        with patch('root_control.RootUsb', side_effect=AssertionError()):
            with self.assertRaises(subprocess.TimeoutExpired):
                marble.boot(self.slot('new'), 'target')
        self.assertTrue(all(call.args[0] == 'target' for call in getvar.call_args_list))
        self.assertEqual(run.call_count, 1)
        self.assertEqual(run.call_args.args[0][1:4], ['-s', 'target', 'boot'])
        self.assertFalse((self.root / 'last-boot').exists())

    @patch('marble.time.sleep')
    @patch('marble.fastboot_devices', side_effect=[subprocess.TimeoutExpired('fastboot', 8),
           subprocess.CalledProcessError(1, 'fastboot'), ['marble'], ['target']])
    @patch('marble.fastboot_var', side_effect=['marble', 'no'])
    def test_wait_survives_enumeration_errors(self, getvar, devices, sleep):
        with patch('root_control.RootUsb', side_effect=AssertionError()):
            self.assertEqual(marble.bootloader('target'), 'target')
        self.assertEqual(devices.call_count, 4)
        self.assertEqual(sleep.call_count, 3)

    @patch('marble.time.sleep')
    @patch('marble.fastboot_devices', side_effect=[['marble'], ['marble'], [], ['serial']])
    @patch('marble.fastboot_var', side_effect=['marble', 'no'])
    @patch('root_control.RootUsb')
    def test_stop_at_bootloader(self, usb, getvar, devices, sleep):
        self.assertEqual(marble.bootloader(), 'serial')
        usb.return_value.command.assert_called_once_with('reboot-bootloader')
        usb.return_value.close.assert_called_once_with()
        self.assertEqual(getvar.call_args.args[:2], ('serial', 'is-userspace'))

    @patch('marble.subprocess.run')
    @patch('marble.fastboot_devices', return_value=['target', 'target'])
    def test_ambiguous_serial_and_expired_wait(self, devices, run):
        slot = self.slot('new')
        with self.assertRaisesRegex(SystemExit, '重复'):
            marble.boot(slot, 'target')
        devices.return_value = []
        with patch('marble.time.monotonic', side_effect=[0, 61]):
            with self.assertRaisesRegex(SystemExit, '超时'):
                marble.boot(slot, 'target')
        run.assert_not_called()


if __name__ == '__main__':
    unittest.main()
