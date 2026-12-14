"""Exercise the package lifecycle in a temporary directory, without USB."""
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
        paths = patch.multiple(marble, ROOT=self.root, FINAL=self.final)
        paths.start()
        self.addCleanup(paths.stop)

    def slot(self, name):
        slot = self.final / name
        slot.mkdir()
        for f in [marble.IMAGE, marble.REPORT, 'kernel.macho', 'kernel.layout.json']:
            (slot / f).touch()
        (slot / marble.REPORT).write_text('{}')
        return slot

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
        output.side_effect = ['a fastboot', 'product: marble'] * 2
        run.side_effect = [subprocess.CalledProcessError(1, 'fastboot'), None]
        with self.assertRaises(subprocess.CalledProcessError):
            marble.boot(new)
        self.assertFalse((self.root / 'last-boot').exists())
        marble.boot(new)
        self.assertEqual(run.call_args.args[0], ['fastboot', '-s', 'a', 'boot', new / marble.IMAGE])
        self.assertEqual(marble.select('last-boot'), new)
        self.assertEqual(marble.select('current'), old)


if __name__ == '__main__':
    unittest.main()
