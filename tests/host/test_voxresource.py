#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercises the optional converter via its CLI using original test textures."""

from io import BytesIO
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile

try:
    from PIL import Image
except ImportError:
    Image = None

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / 'tools'


@unittest.skipUnless(Image is not None, 'install Pillow for the optional resource-pack importer')
class Resources(unittest.TestCase):
    """Verifies precedence, animation, alpha, state overrides, and validation."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.pack = self.folder / 'pack.zip'
        self.base = self.folder / 'vanilla.jar'
        self.output = self.folder / 'overrides.json'

    def archive(self, path, **tiles):
        """Writes a local ZIP from a map of PNG names to original test images."""
        with ZipFile(path, 'w') as archive:
            for name, tile in tiles.items():
                stream = BytesIO()
                tile.save(stream, format='PNG')
                archive.writestr(f'assets/minecraft/textures/blocks/{name}.png', stream.getvalue())

    def cli(self, *args):
        """Invokes the importer exactly as documented."""
        return subprocess.run([sys.executable, TOOLS / 'voxresource.py', self.pack, self.output, *args],
                              text=True, capture_output=True, timeout=5)

    def test_imports_pack_over_base_and_packs_exact_metadata(self):
        """Checks two versions of one tile and first-frame/alpha handling."""
        animation = Image.new('RGBA', (16, 32), (0, 0, 0, 255))
        animation.paste((0, 0, 0, 0), (0, 0, 16, 16))
        self.archive(self.pack, stone=Image.new('RGB', (16, 16), 'black'),
                     wool_colored_blue=animation)
        self.archive(self.base, stone=Image.new('RGB', (16, 16), 'white'),
                     dirt=Image.new('RGB', (16, 16), '#aaaaaa'))
        result = self.cli('--base', self.base)
        self.assertEqual(result.returncode, 0, result.stderr)
        got = json.loads(self.output.read_text())
        self.assertEqual(got['1'], ['33333333'] * 8)
        self.assertEqual(got['3'], ['11111111'] * 8)
        self.assertEqual(got['35:11'], ['00000000'] * 8)
        atlas = self.folder / 'terrain.vxt'
        subprocess.run([sys.executable, TOOLS / 'mkvoxt.py', atlas,
                        '--version', '2', '--overrides', self.output], check=True, timeout=5)
        out = atlas.read_bytes()
        self.assertEqual(out[:4], b'VXT2')
        offset = 4 + 16 * (16 * 35 + 11)
        self.assertEqual(out[offset:offset + 16], bytes(16))

    def test_custom_names_and_base_only(self):
        """Checks custom intra-pack paths without creating state overrides."""
        self.archive(self.pack, **{'custom/tile': Image.new('RGB', (32, 32), 'black')})
        mapping = self.folder / 'map.json'
        mapping.write_text('{"255": "custom/tile.png"}')
        result = self.cli('--base-only', '--map', mapping)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(self.output.read_text()), {'255': ['33333333'] * 8})

    def test_bad_paths_and_ids_do_not_overwrite_output(self):
        """Rejects traversal, bad metadata and out-of-range IDs before writing."""
        self.archive(self.pack, stone=Image.new('RGB', (16, 16), 'black'))
        mapping = self.folder / 'map.json'
        self.output.write_text('unchanged')
        for key, name in (('1', '../stone'), ('256', 'stone'), ('5:16', 'stone')):
            with self.subTest(key=key, name=name):
                mapping.write_text(json.dumps({key: name}))
                result = self.cli('--map', mapping)
                self.assertNotEqual(result.returncode, 0, result.stderr)
                self.assertEqual(self.output.read_text(), 'unchanged')


if __name__ == '__main__':
    unittest.main()
