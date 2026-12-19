# Vox terrain atlases (VXT1 and VXT2)

Build a starter atlas:

```sh
python3 tools/mkvoxt.py terrain.vxt
python3 tools/mkvoxt.py terrain.vxt --version 2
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
client recognizes [75 block IDs and 73 additional visual states](../bin/vox_material.h),
including wood, colored wool, stained clay, ores, bookshelves and quartz.
It also assigns representative tiles to geometry families such as fences,
doors, panes, plants and mounted signs, and distinguishes water from lava.
The expanded catalogue recognizes 196 of the 197 Java 1.8.9 non-air IDs at
some level (a material, a shared model, or invisible collision). This is
not a count of exact models or metadata states. ID 36 is a transient
moving-piston placeholder and still uses coarse terrain; it would need
tile-entity motion/underlying-block data to draw correctly.
VXT1 uses a single tile per supported ID; VXT2 can vary the tile by
metadata. Neither format changes collision or adds alpha blending. It keeps four
common tiles in RAM and fills up to four more slots on demand, at most one
tile after a frame's rays have finished. If more than four other materials
are visible, some use built-in shading until a slot frees up. Without a
valid atlas the built-in textures still work. Relaunch after replacing an
atlas file.

Supply `--overrides tiles.json` to replace individual tiles. Keys are
decimal Minecraft Java 1.8 block IDs (0–255), without leading zeros.
With VXT2, a key like `"35:11"` may also override one exact metadata state
(blue wool). The exact state wins over an ID-only entry. The renderer
normalizes metadata it does not use visually; the catalogue above lists
which states can select different tiles. A tile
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

### Import from a local resource pack

The optional importer needs Pillow; the standalone procedural atlas generator
does not. Use a local ZIP or client JAR you have permission to use:

```sh
python3 tools/voxresource.py my-pack.zip tiles.json --base path/to/1.8.8.jar
python3 tools/mkvoxt.py terrain.vxt --version 2 --overrides tiles.json
```

The importer maps 195 non-air IDs; it intentionally skips the invisible
barrier and the moving-piston placeholder. This does not mean the renderer
uses every imported metadata state. For objects such as signs, banners and
heads it samples a representative entity texture; it does not render
server text, patterns or skins. It samples one representative 1.8 texture per mapped ID and state;
it prefers the pack over the optional base JAR and takes the first frame
of animated strips. PNGs are downsampled to four shades; transparent pixels
are composited onto white, not rendered with alpha. Unmapped or absent
textures retain the starter atlas. `--map` adds custom ID or ID:meta to PNG
name mappings; `--base-only` produces non-metadata keys for VXT1. No
Minecraft art is included in the repository.

## Binary format

- **VXT1:** 4,100 bytes. ASCII `VXT1`, then 256 tiles in ascending block-ID
  order. Tile `id` starts at `4 + 16 * id`.
- **VXT2:** 65,540 bytes. ASCII `VXT2`, then 4,096 tiles in
  `(id << 4) | meta` order. Tile `word` starts at `4 + 16 * word`.

A tile is eight little-endian 16-bit row words, top row first. The leftmost
pixel occupies bits 0–1 of each row. For instance `01230123` is stored as
the two bytes `e4 e4`. Neither format describes per-face, animated, or
transparent materials: geometry and collision are separate.
Voxdetail uses one representative tile for tallgrass (VXT2 key `31:1`)
and one for the shared crop model (mature wheat, `59:7`). VXT1 still
uses the corresponding ID-only tiles.

## Run the experiment

The original Games > Vox entry and its connection form are unchanged.
Build the experimental client explicitly:

```sh
make voxdetail
# Check the linked ARM stack reservation (LLVM llvm-readelf on PATH):
make test-voxdetail-stack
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

Use the optional [VXM1 model table](VOX_MODELS.md) to change supported
small-block geometry independently of the terrain atlas.

### What changes near the player

An 8×8×8 rolling window retains nine bits per cell (576 B of cell data)
alongside the unchanged 2-bit terrain. Slab halves and inner and outer
stair corners use the same occupied half-blocks for aiming and movement.
Wood and Nether-brick fences have visible posts and rails, use neighbor
data to connect, and are 1.5 blocks high for collisions. Wood and Nether
fences do not connect to one another. Doors, trapdoors and gates use the
server's open/closed state; panes and bars use neighboring connections.
Layered snow, carpet and pressure plates are drawn as thin surfaces.
Ascending rails have a continuous incline in all four directions, but
there is no minecart simulation. Compatible normal chests and trapped
chests fill the shared seam; Ender chests remain single. When in a
ladder cell, hold forward into its backing block or press jump to
climb; releasing those controls allows a slow descent.

The renderer lets selected rays pass through clear and tinted glass and
panes in a fixed grayscale stipple. Clear glass reveals more background
than tinted glass. This is not color blending: aiming and collision
still hit glass, and iron bars remain unchanged. Block-use packets carry
the point in sixteenths; door items use targeted placement and food can
still be used in air. Beyond the detailed window, or without neighbor
data, models fall back to simpler geometry.

Normal and redstone torches, levers, buttons and redstone dust can be
aimed at without blocking the player's movement. The client draws dust
connections to supported neighbors on the same layer. It does not model
vertical wire links, show all sixteen signal levels, propagate redstone
power or compute lever/button timers; the server owns those states. The
switches share a compact model. A powered switch or wire is brighter with
the built-in palette and VXT1, and can instead have its own tile with VXT2
(state keys `69:8` and `55:15`).

The additional compact models include linked cobblestone/mossy wall arms,
farmland (15/16 visual, full collision in Java 1.8), soul sand (14/16
collision), and thin oriented repeaters and comparators with separate
on/off tiles. Comparators accept both the powered ID and the [powered bit
in metadata](https://mc-packet-reference.netlify.app/1.8.9/source/net/minecraft/block/blockredstonecomparator/).
The atlas uses wet farmland key `60:7` for moisture 1–7 and
mossy wall key `139:1`. Dry and wet farmland have identical collision.
The near window handles barriers as invisible, solid cells. Plants and
other cutout models use small cuboids rather than the original transparency;
furnishings, portals and pistons have representative silhouettes/tiles.
The server still owns motion, block-entity contents, portals and redstone.
The 9-bit catalogue does not change VXM1 or VXT1/VXT2 compatibility.

### Directional models

Direction is taken from the 1.8.9 block state, not from the texture file.
The fixed world axes are north −Z, south +Z, west −X, and east +X.
The new mappings were cross-checked with the blockstates and models in
[Mojang's Java 1.8.9 client archive](https://launcher.mojang.com/v1/objects/3870888a6c3d349d3771a3e9d16c9bf5e076b908/client.jar).

- Vines draw the enabled wall faces together, with a separate ceiling
  face if the cached block above meets the 1.8.9 solid-material, full-cube
  rule. Glowstone and leaves can support this face; glass cannot. A zero
  face mask with no known support above is not drawn.
- Ladder, wall sign and wall banner keep the four mounts. Standing signs
  and banners quantize 16 values to eight facings, using stepped strips
  for the diagonals. Blank front/back share a silhouette: no text or
  banner patterns are decoded.
- Piston heads face up, down, north, south, west or east with a plate and
  shaft. The shaft is visible and collides, but only the plate is used
  for targeting. Extended piston bases trim the front visually but keep
  their full collision cube. The moving placeholder and sticky-head face detail
  remain out of scope. Closed pistons still use a representative tile.
- Cocoa and tripwire hooks rotate onto their intended edge; skulls
  distinguish wall and floor mounts; hoppers rotate the side spout or
  show the bottom outlet. Species, cocoa growth, skull skins and tripwire
  wire connections are not decoded here.
- Anvil long axis agrees with the legacy facing; diode pins turn around
  on opposite facings and the top texture follows them. Cauldrons have a
  floor and four retaining walls; brewing stands have a low platform
  with a taller center collision column. Fine details are still simplified.

Still separate work: bed head/foot and chest fronts, flat rail axis and
curves, end portal frame eye/top orientation, open gate leaves and
floor-mounted lever axis, per-face textures for furnaces, pumpkins,
dispensers/droppers and directional log ends. The added states use the
existing nine-bit cache and the same atlas tile per model family.

Capture real 128×64 output of these scenes on a host after building the sim:

```sh
make build/host/sim_voxdetail
python3 tests/host/vox_orientation_gallery.py /tmp/vox-gallery
```

### Cutout foliage and ladders

Near vine faces and ladders use fixed, native 8×8 binary coverage masks.
Both sides sample the same plane, so an oblique ray sees the same holes
when viewed from the reverse direction. A ray continues through empty
texels to another vine face or a background block; occupied texels retain the normal texture and lighting. The mask
does not depend on gray values or on a VXT tile being loaded. Custom packs
can replace color tiles but cannot replace these two built-in masks.
Holes do not change aiming, selection or climbing. Signs remain opaque,
and glass keeps its existing checkerboard transparency. The ordinary Vox
client and far terrain are unchanged.

Use `tests/host/vox_cutout_gallery.py` with the host simulator to photograph
a striped wall behind the vine, ladder and sign. `--checkout` can select a
prebuilt baseline simulator for side-by-side comparison.

The experimental client uses a separate disposable column cache at
`/home/.vox-detail`. It backfills the detail window in small reads outside
ray traversal; drawing and turning do not read one tile or block at a
time. Coarse and enhanced files share the header check and layer replay.
An enhanced format 4 layer is still 352 bytes: 288 bytes of 9-bit detail,
followed by 64 contiguous coarse bytes. On a walking-window shift, the
coarse reload can seek past the detail and read the coarse layer once,
without unpacking its detail. The detail backfill still reads the nearby
strips separately. Old experimental cache records are not reused. The cache is rebuilt from
the server each session, not migrated. The experimental
renderer uses 97 reciprocal knots instead of 225 and retains the same
0.03% plus one-unit error test across all ray directions. The estimated extra flash cost of supplemental terrain data is capped at 480 KiB, and only admits supplemental sections with more than 1,152 KiB
initially free. This conservative threshold leaves room for coarse data
and littlefs overhead; it is an estimate, not a storage reservation.
Block changes invalidate stale supplemental data. Cache slots check full chunk
coordinates, including after a long teleport. Replacing the same chunk can
reuse its old detail budget. Ordinary Vox uses its own
`/home/.vox-v2` cache with the same coordinate identity check; neither
on-disk format has changed for this fix.

Run the host integration test without a board:

```sh
make build/host/sim_voxdetail
python3 tests/host/test_vox_detail_sim.py
```

The test drives the simulator with a protocol-47 world over loopback and
checks LCD pixels, selected block coordinates, fence collision, and Flash
backfill when moving between sections or running low on storage.

### Updating the block classifier

The readable protocol-47 rules are in `tools/vox_classify_rules.inc`.
After changing those rules, shared material/shape definitions or detail codes,
run `python3 tools/mkvoxclass.py` and commit `bin/vox_classify_table.inc`.
The generator needs a host C compiler (`--cc`), not a Minecraft JAR. Its
`--check` mode reproduces the table and compares all 65,536 wire words
against the compiled board lookup on the host. Only the lookup is linked into
`voxdetail`. There is no lookup file to install and no per-block flash I/O.

### Optional multi-mob client

`make voxmob` builds `build/experimental/voxmob.nxe` plus the separate
644-byte `build/experimental/mobs.vmb` catalogue. The experiment does not
replace `vox` or `voxdetail`. Its terrain, inventory, controls and optional
atlas are the same as the detailed client. The profiling autopilot (`-a`)
and detailed exit timing report remain in `voxdetail`, not `voxmob`.

Install the NXE as `/bin/voxmob` and the catalogue as
`/usr/share/vox/mobs.vmb`. For example, to install both on an already
matching Standard firmware:

```sh
make voxmob
python3 tools/nnsize.py --programs build/experimental --require voxmob build/compact/nnnix.bin
python3 tools/nnupdate.py --host BOARD_IP --bin build/experimental --vox-mobs build/experimental/mobs.vmb
```

Launch from the local console with `launch voxmob [IP [PORT [NAME]]]` so
the launcher can release the shell and pause the idle network services. The
server must speak Minecraft Java 1.8.x protocol 47 in offline mode, with
compression disabled. Diagnostic firmware does not have enough XIP.

The catalogue covers all 32 vanilla `Spawn Mob` type IDs (50–68, 90–101,
and 120), with their base dimensions from the [official Java 1.8.9 client
archive](https://launcher.mojang.com/v1/objects/3870888a6c3d349d3771a3e9d16c9bf5e076b908/client.jar).
Every mob uses the same gray box style; the dimensions and name differ.
The client keeps at most four live slots; once full, a closer new spawn
can replace the farthest slot, and ties keep the existing slot. Already
discarded mobs need a fresh spawn packet to be tracked again. Relative move,
move/look, teleport, batched despawn and dimension/session resets update
those slots. Only the four selected catalogue records are cached in SRAM;
the ray loop never reads from Flash. Missing or rejected data uses safe
generic dimensions and a `Mob` label (or the legacy `Cow` fallback).

The camera uses the nearest visible box and the terrain hit distance.
The HUD names only the exact center ray's actionable melee target, up to
three blocks. Left-click, press board key `3`, or press USB keyboard `=`
to attack it; holding does not auto-attack or mine behind that target.
Glass can show a mob without making it attackable. A failed pose write
suppresses the attack, and the server decides damage and disappearance.
There is no local AI, player collision, right-click entity interaction,
or monster-specific behavior. Metadata variants (babies, horse variants,
slime size, wither skeleton and elder guardian), the Dragon's moving parts,
and non-mob packets such as players, armor stands, projectiles and items
are not separately represented.

For simulator-only checks, build `build/host/sim_voxmob` and run
`python3 tests/host/test_vox_mobs_sim.py` and
`python3 tests/host/test_vox_mob_transport.py`. The ARM XIP and stack checks
do not establish real-board stack high-water or LCD frame rates.
