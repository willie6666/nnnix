#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the Vox terrain atlas compiler through the CLI."""
import json
import re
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

    def test_vxt2_offsets_and_override_precedence(self):
        with tempfile.TemporaryDirectory() as d:
            out, cfg = Path(d) / 'out', Path(d) / 'config.json'
            cfg.write_text(json.dumps({'35:15': ['33333333'] * 8,
                                       '35': ['11111111'] * 8,
                                       '255:15': ['01230123'] * 8}))
            result = self.run_tool(out, '--version', '2', '--overrides', str(cfg))
            self.assertEqual(result.returncode, 0, result.stderr)
            data = out.read_bytes()
            self.assertEqual(data[:4], b'VXT2')
            self.assertEqual(len(data), 65540)
            offset = 4 + 35 * 256
            self.assertEqual(data[offset:offset+240], b'\x55' * 240)
            self.assertEqual(data[offset+240:offset+256], b'\xff' * 16)
            self.assertEqual(data[-16:], b'\xe4' * 16)
            v1 = self.run_tool(out, '--overrides', str(cfg))
            self.assertNotEqual(v1.returncode, 0)
            self.assertIn('metadata keys require --version 2', v1.stderr)
            self.assertEqual(out.read_bytes(), data)

    def test_every_catalogued_base_and_each_dye_family_discriminate(self):
        header = (TOOL.parents[1] / 'bin/vox_material.h').read_text()
        base = header.split('#define VOX_MATERIAL_VARIANTS', 1)[0]
        ids = [int(block) for block in re.findall(r'X\(\s*\d+,\s*(\d+)\)', base)]
        self.assertGreater(len(ids), 48)
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / 'out'
            result = self.run_tool(path, '--version', '2')
            self.assertEqual(result.returncode, 0, result.stderr)
            data = path.read_bytes()

        def pixels(block, meta=0):
            offset = 4 + (16 * block + meta) * 16
            return data[offset:offset + 16]

        self.assertEqual(len({pixels(block) for block in ids}), len(ids))
        for family in (1, 5, 35, 159):
            upper = {1: 7, 5: 6}.get(family, 16)
            self.assertEqual(len({pixels(family, meta) for meta in range(upper)}), upper)
        self.assertNotEqual(pixels(181), pixels(181, 8))
        shapes = (TOOL.parents[1] / 'bin/vox_render.c').read_text()
        shape_ids = {int(key) for key in re.findall(r'X\(VD_\w+, VD_\w+, (\d+)\)', shapes)}
        self.assertGreaterEqual(len(shape_ids), 22)
        self.assertEqual(len({pixels(block) for block in (*shape_ids, 9, 11)}), len(shape_ids) + 2)
        extra = (TOOL.parents[1] / 'bin/vox_extra.h').read_text()
        extra_ids = {int(block) for block in re.findall(r'X\((\d+), [A-Z_]+\)', extra)}
        self.assertEqual(len(extra_ids), 44)
        for block in extra_ids - {36, 166}:
            self.assertNotEqual(pixels(block), pixels(255), block)
        for block, meta in ((60, 7), (139, 1)):
            self.assertNotEqual(pixels(block), pixels(block, meta))
        self.assertNotEqual(pixels(93), pixels(94))
        self.assertNotEqual(pixels(149), pixels(150))
        self.assertNotEqual(pixels(55), pixels(55, 15))
        self.assertNotEqual(pixels(69), pixels(69, 8))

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
