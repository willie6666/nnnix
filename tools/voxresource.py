#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert local Minecraft 1.8 block textures to mkvoxt JSON overrides."""

import argparse
from contextlib import ExitStack
from io import BytesIO
import json
from pathlib import Path
import re
import sys
import zipfile

# One representative face per block. Resource packs do not need every file:
# prefer the selected pack, then an optional local vanilla 1.8 jar.
FACES = {
    '1': 'stone', '2': 'grass_top', '3': 'dirt', '4': 'cobblestone',
    '5': 'planks_oak', '7': 'bedrock', '12': 'sand', '13': 'gravel',
    '14': 'gold_ore', '15': 'iron_ore', '16': 'coal_ore', '17': 'log_oak',
    '18': 'leaves_oak', '19': 'sponge', '20': 'glass', '21': 'lapis_ore',
    '22': 'lapis_block', '23': 'dispenser_front_horizontal',
    '24': 'sandstone_normal', '25': 'noteblock', '29': 'piston_side',
    '33': 'piston_side', '35': 'wool_colored_white', '41': 'gold_block',
    '42': 'iron_block', '43': 'stone_slab_top', '45': 'brick', '46': 'tnt_side',
    '47': 'bookshelf', '48': 'cobblestone_mossy', '49': 'obsidian',
    '50': 'torch_on', '55': 'redstone_dust_cross', '69': 'lever',
    '75': 'redstone_torch_off', '76': 'redstone_torch_on',
    '56': 'diamond_ore', '57': 'diamond_block',
    '58': 'crafting_table_front', '60': 'farmland_dry',
    '61': 'furnace_front_off', '62': 'furnace_front_on', '73': 'redstone_ore',
    '74': 'redstone_ore', '79': 'ice', '80': 'snow', '81': 'cactus_side',
    '82': 'clay', '84': 'jukebox_side', '86': 'pumpkin_side',
    '87': 'netherrack', '88': 'soul_sand', '89': 'glowstone',
    '91': 'pumpkin_face_on', '95': 'glass_white', '97': 'stone', '98': 'stonebrick',
    '99': 'mushroom_block_skin_brown', '100': 'mushroom_block_skin_red',
    '103': 'melon_side', '110': 'mycelium_top', '112': 'nether_brick',
    '121': 'end_stone', '123': 'redstone_lamp_off',
    '124': 'redstone_lamp_on', '125': 'planks_oak', '129': 'emerald_ore', '133': 'emerald_block',
    '137': 'command_block', '152': 'redstone_block', '153': 'quartz_ore',
    '155': 'quartz_block_side', '158': 'dropper_front_horizontal',
    '159': 'hardened_clay_stained_white', '161': 'leaves_acacia',
    '162': 'log_acacia', '165': 'slime',
    '168': 'prismarine_rough', '169': 'sea_lantern', '170': 'hay_block_side',
    '172': 'hardened_clay', '173': 'coal_block', '174': 'ice_packed',
    '179': 'red_sandstone_normal', '181': 'red_sandstone_normal',
    # Near models share one representative family tile when their geometry
    # code only records a shape, not a particular wood/stone variant.
    '9': 'water_still', '11': 'lava_still', '26': 'bed_feet_top',
    '44': 'stone_slab_top', '53': 'planks_oak', '54': 'planks_oak',
    '59': 'wheat_stage_7', '64': 'door_wood_lower', '65': 'ladder',
    '66': 'rail_normal', '70': 'planks_oak', '78': 'snow', '85': 'planks_oak',
    '92': 'cake_top', '96': 'trapdoor', '101': 'iron_bars', '102': 'glass',
    '107': 'planks_oak', '111': 'waterlily', '113': 'nether_brick',
    '151': 'daylight_detector_top', '160': 'glass_white', '171': 'wool_colored_white',
}
COLOURS = ('white', 'orange', 'magenta', 'light_blue', 'yellow', 'lime',
           'pink', 'gray', 'silver', 'cyan', 'purple', 'blue', 'brown',
           'green', 'red', 'black')
KINDS = {
    1: ('stone', 'stone_granite', 'stone_granite_smooth', 'stone_diorite',
        'stone_diorite_smooth', 'stone_andesite', 'stone_andesite_smooth'),
    3: ('dirt', 'coarse_dirt', 'dirt_podzol_top'),
    5: tuple('planks_' + s for s in ('oak', 'spruce', 'birch', 'jungle', 'acacia', 'big_oak')),
    12: ('sand', 'red_sand'),
    17: tuple('log_' + s for s in ('oak', 'spruce', 'birch', 'jungle')),
    18: tuple('leaves_' + s for s in ('oak', 'spruce', 'birch', 'jungle')),
    19: ('sponge', 'sponge_wet'),
    24: ('sandstone_normal', 'sandstone_carved', 'sandstone_smooth'),
    35: tuple('wool_colored_' + s for s in COLOURS),
    43: ('stone_slab_top', 'sandstone_normal', 'planks_oak', 'cobblestone',
         'brick', 'stonebrick', 'nether_brick', 'quartz_block_side'),
    95: tuple('glass_' + s for s in COLOURS),
    98: ('stonebrick', 'stonebrick_mossy', 'stonebrick_cracked', 'stonebrick_carved'),
    125: tuple('planks_' + s for s in ('oak', 'spruce', 'birch', 'jungle', 'acacia', 'big_oak')),
    155: ('quartz_block_side', 'quartz_block_chiseled', 'quartz_block_lines'),
    159: tuple('hardened_clay_stained_' + s for s in COLOURS),
    161: ('leaves_acacia', 'leaves_big_oak'),
    162: ('log_acacia', 'log_big_oak'),
    168: ('prismarine_rough', 'prismarine_bricks', 'prismarine_dark'),
    179: ('red_sandstone_normal', 'red_sandstone_carved', 'red_sandstone_smooth'),
}
ASSET_ROOT = 'assets/minecraft/textures/blocks/'
MAX_PNG = 8 * 1024 * 1024
KEY = re.compile(r'(?:0|[1-9][0-9]{0,2})(?::(?:0|[1-9]|1[0-5]))?')
NAME = re.compile(r'[a-z0-9_/-]+(?:\.png)?')


def filename(name):
    """Restricts mappings to block textures inside the archive."""
    if not isinstance(name, str) or not NAME.fullmatch(name) or any(not p for p in name.split('/')):
        raise ValueError(f'invalid block texture path: {name!r}')
    return ASSET_ROOT + name + ('' if name.endswith('.png') else '.png')


def convert_png(data, image):
    """Returns 8x8 LCD shades; uses the first frame of animated strip textures."""
    try:
        opened = image.open(BytesIO(data), formats=['PNG'])
    except image.DecompressionBombError as exc:
        raise ValueError('texture dimensions exceed the importer limit') from exc
    with opened as raw:
        width, height = raw.size
        if not 1 <= width <= 2048 or not 1 <= height <= 8192 or width * height > 4_194_304:
            raise ValueError('texture dimensions exceed the importer limit')
        if height > width and height % width == 0:
            raw = raw.crop((0, 0, width, width))
        # The LCD has no alpha channel. Use white where the source has none.
        rgba = raw.convert('RGBA')
        white = image.new('RGBA', rgba.size, 'white')
        pixels = image.alpha_composite(white, rgba).convert('L').resize((8, 8), image.Resampling.BOX)
        return [''.join(str((255 - pixels.getpixel((x, y)) + 42) // 85) for x in range(8))
                for y in range(8)]


def convert(archives, mapping, image):
    """Returns overrides for mapped textures present in any supplied archive."""
    output, tiles = {}, {}
    for key, name in mapping.items():
        asset = filename(name)
        if asset not in tiles:
            for archive in archives:
                try:
                    info = archive.getinfo(asset)
                except KeyError:
                    continue
                if info.file_size > MAX_PNG:
                    raise ValueError(f'{asset}: PNG exceeds importer limit')
                with archive.open(info) as member:
                    tiles[asset] = convert_png(member.read(MAX_PNG + 1), image)
                break
            else:
                tiles[asset] = None
        if tiles[asset] is not None:
            output[key] = tiles[asset]
    return output


def main():
    """Writes overrides only after successful decoding of the local input files."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pack', type=Path, help='local resource-pack ZIP or Minecraft 1.8 client JAR')
    parser.add_argument('output', type=Path, help='JSON overrides for tools/mkvoxt.py')
    parser.add_argument('--base', type=Path, help='optional local fallback 1.8 JAR')
    parser.add_argument('--map', type=Path, help='add JSON mappings from ID or ID:meta to PNG name')
    parser.add_argument('--base-only', action='store_true', help='omit metadata keys for VXT1')
    args = parser.parse_args()
    try:
        try:
            from PIL import Image
        except ImportError as exc:
            raise RuntimeError('this optional importer requires Pillow: python3 -m pip install pillow') from exc
        mapping = dict(FACES)
        if not args.base_only:
            mapping['181:8'] = 'red_sandstone_smooth'
            # Java tints the same source sprite at runtime; keep the atlas
            # generator's different active texture for each of these blocks.
            for block in ('55', '69'):
                mapping[block + ':0'] = mapping.pop(block)
            for block_id, states in KINDS.items():
                mapping.update({f'{block_id}:{meta}': name for meta, name in enumerate(states)})
        if args.map:
            extra = json.loads(args.map.read_text(encoding='utf-8'))
            if not isinstance(extra, dict):
                raise ValueError('--map must be a JSON object')
            for key, name in extra.items():
                if not KEY.fullmatch(key) or int(key.split(':')[0]) > 255 or (':' in key and args.base_only):
                    raise ValueError(f'invalid mapping key: {key!r}')
                filename(name)
            mapping.update(extra)
        with ExitStack() as stack:
            archives = [stack.enter_context(zipfile.ZipFile(path)) for path in (args.pack, args.base) if path]
            result = convert(archives, mapping, Image)
        if not result:
            raise ValueError('no mapped Minecraft 1.8 block PNG textures found')
        args.output.write_text(json.dumps(result, indent=2, sort_keys=True) + '\n', encoding='utf-8')
        print(f'{len(result)} texture overrides written to {args.output}')
    except (OSError, ValueError, RuntimeError, zipfile.BadZipFile) as exc:
        print(f'{parser.prog}: {exc}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
