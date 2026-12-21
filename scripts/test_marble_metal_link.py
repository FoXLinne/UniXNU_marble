"""Regression tests for the arm64e NativeMetal link step."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

REWRITE = Path(__file__).resolve().parents[1] / 'ios27/source/scripts/rust-pac-rewrite.py'


class MetalLinkTests(unittest.TestCase):
    def rewrite(self, words):
        # An in-memory __text fixture with the same section-to-file mapping as the bundle.
        code = struct.pack(f'<{len(words)}I', *words)
        image = bytearray(128)
        struct.pack_into('<I', image, 16, 1)
        struct.pack_into('<II16sQQQ', image, 32, 0x19, 72, b'__TEXT', 0x1000, 128 + len(code), 0)
        size = hex(len(code))
        lines = ['# Object files:', '[  1] libmetal.a(plan.o)', '# Sections:',
                 f'0x1080 {size} __TEXT __text', '# Symbols:',
                 f'0x1080 {size} [  1] prepare_batch_impl']
        lines.extend(f'{hex(0x2000 + 16 * n)} 0x0c [  2] _nmb_pac_call_x{n}' for n in range(30))
        with tempfile.TemporaryDirectory() as tmp:
            binary, link_map = Path(tmp) / 'fixture', Path(tmp) / 'fixture.map'
            binary.write_bytes(image + code)
            link_map.write_text('\n'.join(lines))
            subprocess.run([sys.executable, REWRITE, binary, link_map, 'libmetal.a'],
                           capture_output=True, check=True)
            return list(struct.unpack(f'<{len(words)}I', binary.read_bytes()[128:]))

    def test_local_switch_preserves_geometry(self):
        # Rust 1.98 prepare_batch_impl keeps local_size.x / src_tex_height live in x16
        # across the switch. compute_tiled63_layout schedules a move before its branch.
        words = [0xD360FD10, 0x10000089, 0x7868796A, 0x8B0A0929, 0xD61F0120,
                 0xF9023BF0, 0x100000AC, 0x386A696D, 0x8B0D098C, 0xAA1403F7,
                 0xD61F0180, 0xD65F03C0]
        self.assertEqual(self.rewrite(words), words)

    def test_backward_switch_target(self):
        # The other prepare_batch_impl dispatch uses a negative ADR displacement.
        # Place its case label exactly at the start of the synthetic function.
        words = [0xD503201F] * 86 + [0x10FFF549, 0x7868796A, 0x8B0A0929, 0xD61F0120]
        self.assertEqual(self.rewrite(words), words)

    def test_link_register_is_unchanged(self):
        words = [0xD63F03C0, 0xD61F03C0]
        self.assertEqual(self.rewrite(words), words)

    def test_call_and_tail_call_still_use_the_bridge(self):
        # A nonlocal ADR, mismatched index, or overwritten destination is not a switch.
        for seq in ([0x10000089, 0x7868796A, 0x8B0A0929, 0xD63F0120],
                    [0x10008089, 0x7868796A, 0x8B0A0929, 0xD61F0120],
                    [0x10000089, 0x7868796B, 0x8B0A0929, 0xD61F0120],
                    [0x10000089, 0x7868796A, 0x8B0A0929, 0xAA1403E9, 0xD61F0120],
                    [0xD61F0120]):
            with self.subTest(seq=seq):
                base = 0x94000000 if seq[-1] == 0xD63F0120 else 0x14000000
                offset = (0x2090 - 0x1080) // 4 - (len(seq) - 1)
                self.assertEqual(self.rewrite(seq + [0xD65F03C0]),
                                 [*seq[:-1], base | offset, 0xD65F03C0])


if __name__ == '__main__':
    unittest.main()
