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
client recognizes [48 full-cube block IDs](../bin/vox_material.h), including
bricks, wool, ores, bookshelves, quartz and both log IDs. It keeps four
common tiles in RAM and fills up to four more slots on demand, at most one
tile after a frame's rays have finished. If more than four other materials
are visible, some use built-in shading until a slot frees up. Without a
valid atlas the built-in textures still work. Relaunch after replacing an
atlas file.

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

## Run the experiment

The original Games > Vox entry and its connection form are unchanged.
Build the experimental client explicitly:

```sh
make voxdetail
```

Install the experimental client separately on a Standard system, not over
`/bin/vox`:

```sh
python3 tools/nncp.py --host BOARD_IP put build/experimental/voxdetail.nxe /bin/voxdetail
```

Run it with `launch voxdetail IP [PORT [PLAYER]]` to release the Console's
memory.
This experimental client skips the interactive endpoint form. Without
arguments it can reuse the regular Vox saved IP and port, with the player
name from `/etc/vox` or its default.

### What changes near the player

An 8×8×8 rolling window retains one byte per cell (512 B of cell data)
alongside the unchanged 2-bit terrain. Slab halves and inner and outer
stair corners use the same occupied half-blocks for aiming and movement.
Wood and Nether-brick fences have visible posts and rails, use neighbor
data to connect, and are 1.5 blocks high for collisions. Wood and Nether
fences do not connect to one another. Gates connect to fences but still
use the original simplified model and interaction. Outside the detailed window, or without neighbor or source data, rendering falls back
to simpler geometry. Transparent models and exact per-metadata textures
are not in this experiment.

The experimental client uses a separate disposable column cache at
`/home/.vox-detail`. It backfills the detail window in small reads outside
ray traversal; drawing and turning do not read one tile or block at a
time. Supplemental terrain data is capped at 480 KiB of logical file
data, and only admits supplemental sections with more than 1,152 KiB
initially free. This conservative threshold leaves room for coarse data
and littlefs overhead; it is an estimate, not a storage reservation.
Block changes invalidate stale supplemental data; ordinary Vox's
`/home/.vox-v2` is untouched.

Run the host integration test without a board:

```sh
make build/host/sim_voxdetail
python3 tests/host/test_vox_detail_sim.py
```

The test drives the simulator with a protocol-47 world over loopback and
checks LCD pixels, selected block coordinates, fence collision, and Flash
backfill when moving between sections or running low on storage.
