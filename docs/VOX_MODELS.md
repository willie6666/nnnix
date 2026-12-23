# Vox compact model table (VXM1)

Voxdetail's small, single-box models share a packed table. The built-in table
preserves their default geometry; no file is needed to use these models.
An optional `/usr/share/vox/models.vxm` file overrides the table at startup.
It is read once, not while drawing, aiming or testing collision. A validated
file replaces the 78-byte table already in RAM; it does not allocate a second
copy. Restart Vox after replacing the file. The built-in defaults occupy NXE
initialized data rather than XIP code space.

Generate a default table or customize a named box:

```sh
python3 tools/mkvoxmodel.py models.vxm
python3 tools/mkvoxmodel.py models.vxm --overrides boxes.json
```

On a trusted board connection with HTTP and Telnet enabled, install and
verify the optional table without flashing:

```sh
python3 tools/nnupdate.py --host BOARD_IP --vox-models models.vxm
```

Add `--vox-atlas terrain.vxt` to the same command to install both resources.
Omit the model file entirely to keep the built-in geometry.

For example, moving just the standing torch's bounds:

```json
{"torch_5": [[6, 0, 6], [10, 10, 10]]}
```

Both corners are XYZ in sixteenths of a block. The upper corner is exclusive.
Each component must be an integer, with `0 <= lower < upper <= 16`.
The exact names appear in the record list below and in the generator.
The format changes only Voxdetail's local model approximation. A server still
controls the actual block state, placement and movement rules. In particular,
changing the size of a bed, chest, or other solid model can change *local*
collision prediction without changing the server's collision rules.

## Binary format

VXM1 is exactly **82 bytes**: ASCII `VXM1` followed by 26 records of three bytes.
A record stores X, Y, then Z. For each axis, the low nibble is the lower
coordinate and the high nibble is the upper coordinate minus one. For example,
the full interval `[0, 16)` encodes as `f0`, and `[15, 16)` as `ff`.
A file with an invalid length, magic, or empty box is rejected as a whole.

| Indices | Record order |
| --- | --- |
| 0–8 | `carpet`, `rail`, `plate`, `lily`, `crop`, `bed`, `sensor`, `chest`, `cactus` |
| 9–13 | `torch_1` through `torch_5`: four wall mounts, then standing |
| 14–19 | `switch_off_0` through `switch_off_5`: ceiling, four walls, floor |
| 20–25 | `switch_on_0` through `switch_on_5`: same faces, active |

The table contains neither textures nor a general Minecraft model archive.
Connected geometry, wire branches, sloped rails, stairs, paired doors and
collision rules remain procedural. Slab and stair aiming/collision reuse
the same cuboid enumeration and stair-join state. The visual families of regular, lit
redstone and unlit redstone torches reuse the same five mounting boxes.
Levers and buttons reuse the same switch boxes. The additional 9-bit block
families have their own shared compact model catalogue. They do not change
the VXM1 table or require an override file. See [the terrain atlas guide](VOX_TERRAIN_ATLAS.md)
for scope and compatibility.

When editing the default geometry, regenerate the checked-in C include:

```sh
python3 tools/mkvoxmodel.py bin/vox_models.inc --format c
python3 tests/host/test_mkvoxmodel.py
```
