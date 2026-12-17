# Vox terrain atlas (VXT1)

Build a starter atlas:

```sh
python3 tools/mkvoxt.py terrain.vxt
```

The starter tiles are original drawings, not Minecraft assets. The compiler
uses only the Python standard library. The target asset path is
`/usr/share/vox/terrain.vxt`. This is an optional resource file for Vox,
not a firmware image or an NXE.

To install just the atlas over a trusted board connection after enabling
HTTP and Telnet, use:

```sh
python3 tools/nnupdate.py --host BOARD_IP --vox-atlas terrain.vxt
```

This verifies the transferred bytes and does not flash or reboot the board.
The original `vox` does not read the atlas. The experimental `voxdetail`
client currently uses only tiles 1 (stone), 3 (dirt), 5 (planks) and 17
(logs, also used for ID 162). Other entries are reserved for later support.
Without a valid atlas, built-in textures still work.

Supply `--overrides tiles.json` to replace individual tiles. Keys are
decimal Minecraft Java 1.8 block IDs (0–255), without leading zeros. A tile
is eight rows, each eight characters. The four shades are `0` (white)
through `3` (black). For example, this replaces only block 5 (planks):

```json
{
  "5": [
    "01010101",
    "11111111",
    "11111111",
    "22222222",
    "10101010",
    "11111111",
    "11111111",
    "22222222"
  ]
}
```

## Binary format

An atlas is exactly 4,100 bytes: ASCII `VXT1`, then 256 tiles in ascending
block ID order. Tile `id` starts at byte offset `4 + 16 * id`. A tile
contains eight little-endian 16-bit row words, top row first; its leftmost
pixel occupies bits 0–1 of each row. For instance `01230123` is stored as
the two bytes `e4 e4`.

There is one tile per numeric block ID. VXT1 does not describe transparency,
separate face textures, or per-metadata texture selection. It also does not
describe the shape of the block: geometry and collision are separate from
the atlas.
