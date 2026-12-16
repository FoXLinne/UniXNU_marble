"""Host-only checks for NativeMetal shader seed selection."""
import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import build_ios18_native_metal as build


class SeedPackTests(unittest.TestCase):
    def test_selection(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with patch.object(build, 'OUT_ROOT', root):
                self.assertIsNone(build.parse_args([]).seed_pack)
                default = root / 'air-cache.nmpack'
                default.touch()
                self.assertEqual(build.parse_args([]).seed_pack, default)
                self.assertIsNone(build.parse_args(['--no-seed-pack']).seed_pack)
                custom = root / 'custom.nmpack'
                custom.touch()
                self.assertEqual(build.parse_args(['--seed-pack', str(custom)]).seed_pack, custom)

    def test_invalid_options_stop_before_sdk_lookup(self):
        with tempfile.TemporaryDirectory() as directory:
            missing = str(Path(directory) / 'missing.nmpack')
            for options in (['--seed-pack', missing], ['--seed-pack', directory],
                            ['--no-seed-pack', '--seed-pack', directory]):
                with self.subTest(options=options), patch.object(sys, 'argv', ['build', *options]), \
                        patch.object(build.subprocess, 'check_output') as sdk, \
                        contextlib.redirect_stderr(io.StringIO()) as errors:
                    sdk.side_effect = AssertionError('unexpected SDK lookup')
                    with self.assertRaises(SystemExit) as stopped:
                        build.main()
                    self.assertEqual(stopped.exception.code, 2)
                    self.assertIn('--seed-pack', errors.getvalue())
                    sdk.assert_not_called()


if __name__ == '__main__':
    unittest.main()
