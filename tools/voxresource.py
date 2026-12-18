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
from typing import NamedTuple, Optional, Tuple
import zipfile

ASSET_ROOT = 'assets/minecraft/textures/blocks/'
ENTITY_ROOT = 'assets/minecraft/textures/entity/'


class EntityFace(NamedTuple):
    name: str
    block_fallback: Optional[str] = None
    # Reference texture width and height, then the unscaled face rectangle.
    crop: Optional[Tuple[int, int, int, int, int, int]] = None


OAK = 'planks_oak'
WOOD = (OAK, 'planks_spruce', 'planks_birch', 'planks_jungle',
        'planks_acacia', 'planks_big_oak')
SLABS = ('stone_slab_top', 'sandstone_normal', OAK, 'cobblestone',
         'brick', 'stonebrick', 'nether_brick', 'quartz_block_side')

# Tile-entity skins are UV maps, not all one face. Only built-in selections
# can read from the entity directory; user --map entries still use blocks/.
SIGN = EntityFace('sign', OAK, (64, 32, 2, 2, 26, 14))
BANNER = EntityFace('banner_base', 'wool_colored_white', (64, 64, 1, 1, 21, 41))
CHEST = (64, 64, 14, 33, 28, 43)

# One representative face per block. Resource packs do not need every file:
# prefer the selected pack, then an optional local vanilla 1.8 jar. The
# renderer may group several IDs or states under one representative tile.
FACES = {
    '1': 'stone', '2': 'grass_top', '3': 'dirt', '4': 'cobblestone',
    '5': OAK, '6': 'sapling_oak', '7': 'bedrock',
    '8': 'water_flow', '9': 'water_still', '10': 'lava_flow', '11': 'lava_still',
    '12': 'sand', '13': 'gravel', '14': 'gold_ore', '15': 'iron_ore',
    '16': 'coal_ore', '17': 'log_oak', '18': 'leaves_oak', '19': 'sponge',
    '20': 'glass', '21': 'lapis_ore', '22': 'lapis_block', '23': 'dispenser_front_horizontal',
    '24': 'sandstone_normal', '25': 'noteblock', '26': 'bed_feet_top',
    '27': 'rail_golden', '28': 'rail_detector',
    '29': 'piston_top_sticky', '30': 'web', '31': 'tallgrass', '32': 'deadbush',
    '33': 'piston_top_normal', '34': 'piston_top_normal', '35': 'wool_colored_white',
    # 36 is a moving-block placeholder with no face of its own.
    '37': 'flower_dandelion', '38': 'flower_rose',
    '39': 'mushroom_brown', '40': 'mushroom_red', '41': 'gold_block', '42': 'iron_block',
    '43': SLABS[0], '44': SLABS[0], '45': 'brick', '46': 'tnt_side',
    '47': 'bookshelf', '48': 'cobblestone_mossy', '49': 'obsidian', '50': 'torch_on',
    '51': 'fire_layer_0', '52': 'mob_spawner', '53': OAK,
    '54': EntityFace('chest/normal', OAK, CHEST), '55': 'redstone_dust_cross',
    '56': 'diamond_ore', '57': 'diamond_block', '58': 'crafting_table_front',
    '59': 'wheat_stage_7', '60': 'farmland_dry', '61': 'furnace_front_off',
    '62': 'furnace_front_on', '63': SIGN, '64': 'door_wood_lower', '65': 'ladder',
    '66': 'rail_normal', '67': 'cobblestone', '68': SIGN, '69': 'lever',
    '70': 'stone', '71': 'door_iron_lower', '72': OAK,
    '73': 'redstone_ore', '74': 'redstone_ore', '75': 'redstone_torch_off',
    '76': 'redstone_torch_on', '77': 'stone', '78': 'snow',
    '79': 'ice', '80': 'snow', '81': 'cactus_side', '82': 'clay', '83': 'reeds',
    '84': 'jukebox_side', '85': OAK, '86': 'pumpkin_side', '87': 'netherrack',
    '88': 'soul_sand', '89': 'glowstone', '90': 'portal', '91': 'pumpkin_face_on',
    '92': 'cake_top', '93': 'repeater_off', '94': 'repeater_on', '95': 'glass_white',
    '96': 'trapdoor', '97': 'stone', '98': 'stonebrick',
    '99': 'mushroom_block_skin_brown', '100': 'mushroom_block_skin_red',
    '101': 'iron_bars', '102': 'glass', '103': 'melon_side',
    '104': 'pumpkin_stem_disconnected', '105': 'melon_stem_disconnected', '106': 'vine',
    '107': OAK, '108': 'brick', '109': 'stonebrick', '110': 'mycelium_top',
    '111': 'waterlily', '112': 'nether_brick', '113': 'nether_brick', '114': 'nether_brick',
    '115': 'nether_wart_stage_2', '116': 'enchanting_table_top',
    '117': 'brewing_stand', '118': 'cauldron_side', '119': EntityFace('end_portal'),
    '120': 'endframe_top', '121': 'end_stone', '122': 'dragon_egg',
    '123': 'redstone_lamp_off', '124': 'redstone_lamp_on',
    '125': OAK, '126': OAK, '127': 'cocoa_stage_0', '128': 'sandstone_normal',
    '129': 'emerald_ore', '130': EntityFace('chest/ender', 'obsidian', CHEST),
    '131': 'trip_wire_source', '132': 'trip_wire', '133': 'emerald_block',
    '134': WOOD[1], '135': WOOD[2], '136': WOOD[3], '137': 'command_block',
    '138': 'beacon', '139': 'cobblestone', '140': 'flower_pot',
    '141': 'carrots_stage_3', '142': 'potatoes_stage_3', '143': OAK,
    '144': EntityFace('skeleton/skeleton', None, (64, 32, 8, 8, 16, 16)),
    '145': 'anvil_top_damaged_0',
    '146': EntityFace('chest/trapped', OAK, CHEST),
    '147': 'gold_block', '148': 'iron_block', '149': 'comparator_off',
    '150': 'comparator_on', '151': 'daylight_detector_top', '152': 'redstone_block',
    '153': 'quartz_ore', '154': 'hopper_outside', '155': 'quartz_block_side',
    '156': 'quartz_block_side', '157': 'rail_activator', '158': 'dropper_front_horizontal',
    '159': 'hardened_clay_stained_white', '160': 'glass_white',
    '161': 'leaves_acacia', '162': 'log_acacia', '163': WOOD[4], '164': WOOD[5],
    '165': 'slime',
    # 166 is invisible in ordinary world rendering.
    '167': 'iron_trapdoor', '168': 'prismarine_rough', '169': 'sea_lantern',
    '170': 'hay_block_side', '171': 'wool_colored_white', '172': 'hardened_clay',
    '173': 'coal_block', '174': 'ice_packed', '175': 'double_plant_sunflower_front',
    '176': BANNER, '177': BANNER, '178': 'daylight_detector_inverted_top',
    '179': 'red_sandstone_normal', '180': 'red_sandstone_normal',
    '181': 'red_sandstone_normal', '182': 'red_sandstone_normal',
    '183': WOOD[1], '184': WOOD[2], '185': WOOD[3], '186': WOOD[5], '187': WOOD[4],
    '188': WOOD[1], '189': WOOD[2], '190': WOOD[3], '191': WOOD[5], '192': WOOD[4],
    '193': 'door_spruce_lower', '194': 'door_birch_lower', '195': 'door_jungle_lower',
    '196': 'door_acacia_lower', '197': 'door_dark_oak_lower',
}
COLOURS = ('white', 'orange', 'magenta', 'light_blue', 'yellow', 'lime',
           'pink', 'gray', 'silver', 'cyan', 'purple', 'blue', 'brown',
           'green', 'red', 'black')
SAPLINGS = tuple('sapling_' + s for s in ('oak', 'spruce', 'birch', 'jungle', 'acacia', 'roofed_oak'))
DOORS = (64, 71, 193, 194, 195, 196, 197)

KINDS = {
    1: ('stone', 'stone_granite', 'stone_granite_smooth', 'stone_diorite',
        'stone_diorite_smooth', 'stone_andesite', 'stone_andesite_smooth'),
    3: ('dirt', 'coarse_dirt', 'dirt_podzol_top'),
    5: WOOD,
    6: SAPLINGS,
    12: ('sand', 'red_sand'),
    17: tuple('log_' + s for s in ('oak', 'spruce', 'birch', 'jungle')),
    18: tuple('leaves_' + s for s in ('oak', 'spruce', 'birch', 'jungle')),
    19: ('sponge', 'sponge_wet'),
    24: ('sandstone_normal', 'sandstone_carved', 'sandstone_smooth'),
    31: ('deadbush', 'tallgrass', 'fern'),
    35: tuple('wool_colored_' + s for s in COLOURS),
    38: tuple('flower_' + s for s in ('rose', 'blue_orchid', 'allium', 'houstonia',
                                     'tulip_red', 'tulip_orange', 'tulip_white',
                                     'tulip_pink', 'oxeye_daisy')),
    43: SLABS,
    44: SLABS * 2,
    59: tuple(f'wheat_stage_{i}' for i in range(8)),
    60: ('farmland_dry',) + ('farmland_wet',) * 7,
    95: tuple('glass_' + s for s in COLOURS),
    97: ('stone', 'cobblestone', 'stonebrick', 'stonebrick_mossy',
         'stonebrick_cracked', 'stonebrick_carved'),
    98: ('stonebrick', 'stonebrick_mossy', 'stonebrick_cracked', 'stonebrick_carved'),
    115: ('nether_wart_stage_0', 'nether_wart_stage_1', 'nether_wart_stage_1', 'nether_wart_stage_2'),
    125: WOOD,
    126: (*WOOD, OAK, OAK, *WOOD),
    127: tuple(f'cocoa_stage_{i >> 2}' for i in range(12)),
    139: ('cobblestone', 'cobblestone_mossy'),
    141: tuple(f'carrots_stage_{i}' for i in (0, 0, 1, 1, 2, 2, 2, 3)),
    142: tuple(f'potatoes_stage_{i}' for i in (0, 0, 1, 1, 2, 2, 2, 3)),
    145: tuple(f'anvil_top_damaged_{i >> 2}' for i in range(12)),
    155: ('quartz_block_side', 'quartz_block_chiseled', 'quartz_block_lines'),
    159: tuple('hardened_clay_stained_' + s for s in COLOURS),
    160: tuple('glass_' + s for s in COLOURS),
    161: ('leaves_acacia', 'leaves_big_oak'),
    162: ('log_acacia', 'log_big_oak'),
    168: ('prismarine_rough', 'prismarine_bricks', 'prismarine_dark'),
    171: tuple('wool_colored_' + s for s in COLOURS),
    175: ('double_plant_sunflower_front', 'double_plant_syringa_top', 'double_plant_grass_top',
          'double_plant_fern_top', 'double_plant_rose_top', 'double_plant_paeonia_top'),
    179: ('red_sandstone_normal', 'red_sandstone_carved', 'red_sandstone_smooth'),
}

MAX_PNG = 8 * 1024 * 1024
KEY = re.compile(r'(?:0|[1-9][0-9]{0,2})(?::(?:0|[1-9]|1[0-5]))?')
NAME = re.compile(r'[a-z0-9_/-]+(?:\.png)?')


def filename(name):
    """Restricts mappings to block textures inside the archive."""
    if not isinstance(name, str) or not NAME.fullmatch(name) or any(not p for p in name.split('/')):
        raise ValueError(f'invalid block texture path: {name!r}')
    return ASSET_ROOT + name + ('' if name.endswith('.png') else '.png')


def convert_png(data, image, crop=None):
    """Returns 8x8 LCD shades; uses the first frame of animated strip textures."""
    try:
        opened = image.open(BytesIO(data), formats=['PNG'])
    except image.DecompressionBombError as exc:
        raise ValueError('texture dimensions exceed the importer limit') from exc
    with opened as raw:
        width, height = raw.size
        if not 1 <= width <= 2048 or not 1 <= height <= 8192 or width * height > 4_194_304:
            raise ValueError('texture dimensions exceed the importer limit')
        if crop is not None:
            sw, sh, x0, y0, x1, y1 = crop
            raw = raw.crop((x0 * width // sw, y0 * height // sh,
                            (x1 * width + sw - 1) // sw, (y1 * height + sh - 1) // sh))
        elif height > width and height % width == 0:
            raw = raw.crop((0, 0, width, width))
        # The LCD has no alpha channel. Use white where the source has none.
        rgba = raw.convert('RGBA')
        white = image.new('RGBA', rgba.size, 'white')
        pixels = image.alpha_composite(white, rgba).convert('L').resize((8, 8), image.Resampling.BOX)
        return [''.join(str((255 - pixels.getpixel((x, y)) + 42) // 85) for x in range(8))
                for y in range(8)]


def sources(face):
    """Archive paths and optional crop, in preference order per archive."""
    if isinstance(face, EntityFace):
        yield ENTITY_ROOT + face.name + '.png', face.crop
        if face.block_fallback:
            yield filename(face.block_fallback), None
    else:
        yield filename(face), None


def convert(archives, mapping, image):
    """Returns overrides for mapped textures present in any supplied archive."""
    output, tiles = {}, {}
    for key, face in mapping.items():
        if face not in tiles:
            tiles[face] = read_tile(archives, face, image)
        if tiles[face] is not None:
            output[key] = tiles[face]
    return output


def read_tile(archives, face, image):
    for archive in archives:
        for asset, crop in sources(face):
            try:
                info = archive.getinfo(asset)
            except KeyError:
                continue
            if info.file_size > MAX_PNG:
                raise ValueError(f'{asset}: PNG exceeds importer limit')
            with archive.open(info) as member:
                return convert_png(member.read(MAX_PNG + 1), image, crop)
    return None


def builtin_mapping(base_only):
    mapping = dict(FACES)
    if base_only:
        return mapping
    # Java tints the same source sprite at runtime; keep the atlas generator's
    # different active texture for each of these blocks.
    for block in ('55', '69'):
        mapping[block + ':0'] = mapping.pop(block)
    for block_id, states in KINDS.items():
        mapping.update({f'{block_id}:{meta}': name for meta, name in enumerate(states)})
    mapping.update({f'6:{8 + meta}': name for meta, name in enumerate(SAPLINGS)})
    for block in (29, 33, 34):
        for direction in range(6):
            if block == 34:
                mapping[f'{block}:{8 + direction}'] = 'piston_top_sticky'
            else:
                mapping[f'{block}:{8 + direction}'] = 'piston_inner'
    for block, name in ((27, 'rail_golden'), (28, 'rail_detector'), (157, 'rail_activator')):
        mapping.update({f'{block}:{8 + meta}': name + '_powered' for meta in range(6)})
    for block in DOORS:
        mapping.update({f'{block}:{meta}': FACES[str(block)][:-5] + 'upper'
                        for meta in range(8, 12)})
    mapping['181:8'] = 'red_sandstone_smooth'
    # Valid upper slab metadata shares the lower slab's material.
    mapping['182:8'] = FACES['182']
    return mapping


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
        mapping = builtin_mapping(args.base_only)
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
