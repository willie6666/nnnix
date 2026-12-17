#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the Vox terrain atlas compiler through the CLI."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


TOOL = Path(__file__).resolve().parents[2] / 'tools/mkvoxt.py'


class AtlasTest(unittest.TestCase):
    def run_tool(self, out, *args):
        return subprocess.run([sys.executable, str(TOOL), str(out), *args],
                              capture_output=True, text=True)

    def test_starter_complete_deterministic_and_distinct(self):
        with tempfile.TemporaryDirectory() as d:
            a, b = Path(d) / 'one', Path(d) / 'two'
            for out in (a, b):
                result = self.run_tool(out)
                self.assertEqual(result.returncode, 0, result.stderr)
            data = a.read_bytes()
            self.assertEqual(data, b.read_bytes())
            self.assertEqual(data[:4], b'VXT1')
            self.assertEqual(len(data), 4100)
            ids = (1, 3, 5, 17, 2, 4, 12, 14, 16, 35, 45, 47, 49, 89, 98, 162)
            tiles = [data[4 + i * 16:20 + i * 16] for i in ids]
            self.assertEqual(len(set(tiles)), len(ids))

    def test_exact_byte_order_and_offsets(self):
        with tempfile.TemporaryDirectory() as d:
            out, cfg = Path(d) / 'out', Path(d) / 'config.json'
            cfg.write_text(json.dumps({'255': ['01230123', '32103210'] + ['00000000'] * 6,
                                       '0': ['11111111'] * 8}))
            result = self.run_tool(out, '--overrides', str(cfg))
            self.assertEqual(result.returncode, 0, result.stderr)
            data = out.read_bytes()
            self.assertEqual(data[4:20], b'\x55' * 16)
            self.assertEqual(data[4084:], b'\xe4\xe4\x1b\x1b' + bytes(12))

    def test_invalid_override_preserves_existing_atlas(self):
        invalid = (
            '[]',
            '{"256": []}',
            '{"1": [], "1": []}',
            '{"01": []}',
            '{"1": ["00000000"]}',
            json.dumps({'1': ['00000004'] * 8}),
            json.dumps({'1': ['００００００００'] * 8}),
            '[[',
        )
        with tempfile.TemporaryDirectory() as d:
            out, cfg = Path(d) / 'out', Path(d) / 'config.json'
            out.write_bytes(b'original')
            for bad in invalid:
                with self.subTest(bad=bad):
                    cfg.write_text(bad, encoding='utf-8')
                    result = self.run_tool(out, '--overrides', str(cfg))
                    self.assertNotEqual(result.returncode, 0)
                    self.assertNotIn('Traceback', result.stderr)
                    self.assertEqual(out.read_bytes(), b'original')


if __name__ == '__main__':
    unittest.main()
