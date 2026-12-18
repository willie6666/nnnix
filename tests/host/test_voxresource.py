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

    def archive(self, path, entities=None, **tiles):
        """Writes a local ZIP using original block and entity test images."""
        with ZipFile(path, 'w') as archive:
            for group, images in (('blocks', tiles), ('entity', entities or {})):
                for name, tile in images.items():
                    stream = BytesIO()
                    tile.save(stream, format='PNG')
                    archive.writestr(f'assets/minecraft/textures/{group}/{name}.png', stream.getvalue())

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

    def test_new_families_and_normalized_states(self):
        """Exercise new terrain, utility and circuitry IDs through both VXT versions."""
        black, white = (Image.new('RGB', (16, 16), color) for color in ('black', 'white'))
        self.archive(self.pack, sapling_oak=white, sapling_roofed_oak=black, fern=black,
                     repeater_off=white, repeater_on=black, comparator_off=white,
                     comparator_on=black, anvil_top_damaged_2=black, hopper_outside=black,
                     farmland_dry=white, farmland_wet=black, cobblestone=white,
                     cobblestone_mossy=black, piston_top_normal=white, piston_top_sticky=black,
                     flower_tulip_orange=black, door_spruce_upper=black,
                     rail_detector_powered=black)
        for version, meta in ((1, None), (2, 0)):
            result = self.cli(*(['--base-only'] if version == 1 else []))
            self.assertEqual(result.returncode, 0, result.stderr)
            got = json.loads(self.output.read_text())
            self.assertNotIn('36', got)
            self.assertNotIn('166', got)
            if version == 1:
                self.assertFalse(any(':' in k for k in got))
            atlas = self.folder / f'terrain{version}.vxt'
            subprocess.run([sys.executable, TOOLS / 'mkvoxt.py', atlas, '--version',
                            str(version), '--overrides', self.output], check=True, timeout=5)
            out = atlas.read_bytes()
            self.assertEqual(out[:4], f'VXT{version}'.encode())
            self.assertEqual(len(out), 4 + 16 * (256 if version == 1 else 4096))

            def tile(block_id, state=meta):
                word = block_id if state is None else block_id * 16 + state
                offset = 4 + 16 * word
                return out[offset:offset + 16]

            dark, light = bytes([255]) * 16, bytes(16)
            self.assertEqual(tile(93), light)
            self.assertEqual(tile(94), dark)
            self.assertEqual(tile(149), light)
            self.assertEqual(tile(150), dark)
            self.assertEqual(tile(154), dark)
            if version == 2:
                for block_id, state in ((6, 13), (28, 10), (31, 2), (34, 8), (38, 5),
                                        (60, 7), (139, 1), (145, 8), (193, 8)):
                    with self.subTest(block_id=block_id, state=state):
                        self.assertEqual(tile(block_id, state), dark)

    def test_entity_faces_use_relative_crops(self):
        """Checks scaled UV cropping and pack/fallback resolution for entity skins."""
        sign = Image.new('RGB', (128, 64), 'white')
        sign.paste('black', (4, 4, 52, 28))  # The sign face at twice vanilla resolution.
        chest = Image.new('RGB', (64, 64), 'white')
        chest.paste('#aaaaaa', (14, 33, 28, 43))
        self.archive(self.pack, entities={'sign': sign, 'chest/normal': chest},
                     wool_colored_white=Image.new('RGB', (16, 16), '#aaaaaa'))
        self.archive(self.base, entities={'banner_base': Image.new('RGB', (64, 64), 'black'),
                                          'end_portal': Image.new('RGB', (32, 32), 'black')})
        result = self.cli('--base', self.base)
        self.assertEqual(result.returncode, 0, result.stderr)
        got = json.loads(self.output.read_text())
        self.assertEqual(got['54'], ['11111111'] * 8)
        self.assertEqual(got['63'], ['33333333'] * 8)
        self.assertEqual(got['68'], got['63'])
        self.assertEqual(got['119'], ['33333333'] * 8)
        self.assertEqual(got['176'], ['11111111'] * 8)  # User pack fallback beats vanilla.
        self.assertEqual(got['177'], got['176'])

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
