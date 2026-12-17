#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify VXM1 geometry and the generated built-in table through the CLI."""

import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / 'tools/mkvoxmodel.py'


class ModelTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.out = self.folder / 'models'
        self.overrides = self.folder / 'boxes.json'

    def run_tool(self, *options):
        return subprocess.run([sys.executable, str(TOOL), str(self.out), *options],
                              capture_output=True, text=True, timeout=5)

    def generate(self, *options):
        result = self.run_tool(*options)
        self.assertEqual(result.returncode, 0, result.stderr)
        return self.out.read_bytes()

    def test_magic_exact_size_and_boundaries(self):
        asset = self.generate()
        self.assertEqual(len(asset), 82)
        self.assertEqual(asset[:4], b'VXM1')
        self.assertEqual(asset[4:7], b'\xf0\x00\xf0')        # full X/Z, 1/16-high carpet
        self.assertEqual(asset[4 + 20 * 3:4 + 21 * 3],
                         b'\xa5\xff\xa5')                   # powered ceiling switch, y=[15,16)
        self.assertEqual(asset[-3:], b'\xa5\x00\xa5')        # powered floor switch, y=[0,1)

    def test_c_fallback_matches_binary(self):
        asset = self.generate()
        header = self.generate('--format', 'c')
        self.assertEqual(header, (ROOT / 'bin/vox_models.inc').read_bytes())
        self.assertEqual(bytes(int(n, 16) for n in re.findall(rb'0x([0-9a-f]{2})', header)),
                         asset[4:])

    def test_exact_override_changes_only_named_box(self):
        default = self.generate()
        self.overrides.write_text(json.dumps({'chest': [[0, 1, 2], [16, 15, 13]]}))
        custom = self.generate('--overrides', str(self.overrides))
        offset = 4 + 7 * 3
        self.assertEqual(custom, default[:offset] + b'\xf0\xe1\xc2' + default[offset + 3:])

    def test_invalid_overrides_do_not_overwrite_output(self):
        default = self.generate()
        for text in (
            '{}x', '[]', '{"unknown":[]}', '{"chest":[],"chest":[]}',
            '{"bed":[[0,0],[1,1,1]]}', '{"bed":[[0,0,0],[0,1,1]]}',
            '{"bed":[[0,2,0],[1,1,1]]}', '{"bed":[[-1,0,0],[1,1,1]]}',
            '{"bed":[[0,0,0],[1,1,17]]}', '{"bed":[[false,0,0],[1,1,1]]}',
            '{"bed":[[0,0,0],[1,1,1.0]]}', '{"bed":[[0,0,"0"],[1,1,1]]}',
        ):
            with self.subTest(text=text):
                self.overrides.write_text(text)
                result = self.run_tool('--overrides', str(self.overrides))
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn('Traceback', result.stderr)
                self.assertEqual(self.out.read_bytes(), default)


if __name__ == '__main__':
    unittest.main()
