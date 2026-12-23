# Vox: how the Minecraft client works

Vox is a Minecraft Java Edition 1.8.x (protocol 47) client for the
NUC140. A server on a computer runs the world; the board joins it, keeps
a small window of blocks around the player and draws it in 3D on the LCD
in four shades of gray. For controls, installation and limits as a player
sees them, read [vox in the user guide](USER_ENV.md#vox-a-minecraft-18-client).
The optional resource files are described in
[terrain atlases and mobs](VOX_TERRAIN_ATLAS.md) and the
[VXM1 model table](VOX_MODELS.md).

## Why protocol 47

The board has 16 KiB of RAM, so it cannot inflate zlib streams (a 32 KiB
window). 1.8 is the first version whose compression can be switched off
(`network-compression-threshold=-1`), and its offline login is three
packets. Chunk sections arrive as raw 16-bit `id << 4 | meta` words, all
the blocks first and the light after them, so the light can be skipped as
it streams. Later versions add packed palettes (1.9), the flattening's
thousands of block states (1.13) and a configuration phase with large NBT
registries (1.20.2), each needing more code than fits.

## The test server

`tools/mcserver.sh start|stop|status|log|cmd 'COMMAND'` runs Paper 1.8.8
(build 445) in the background from `build/mcserver/`, outside the
repository. It expects a Java 8 runtime at `build/mcserver/jre` (the
macOS JRE layout, for example Azul Zulu 8's tar.gz, which needs no
installer) and `build/mcserver/paper-1.8.8-445.jar` from PaperMC's
download API (`fill.papermc.io`); check both against their published
SHA-256. Starting
the first time needs `MC_EULA=yes` to accept the Minecraft EULA. The
script writes these settings once (`server.properties`, except the last two):

```
online-mode=false                 # no Mojang login, no encryption
network-compression-threshold=-1  # no zlib on any packet
level-type=DEFAULT                # the normal terrain generator
view-distance=3                   # 7x7 columns
gamemode=0, difficulty=1          # survival, Easy
spawn-animals=true, spawn-monsters=true, spawn-npcs=false
bukkit.yml: spawn-limits monsters 20
spigot.yml: entity-tracking-range animals 16, monsters 16
```

The last two lines are for Vox's four mob slots. A mob that finds them full
is not drawn until the server announces it again, but it can still attack;
fewer monsters, announced only within 16 blocks, make that rare. A server
set up by an older version of the script keeps its files: change the values
there by hand while it is stopped. Creepers blow holes in the world; `cmd
'gamerule mobGriefing false'` prevents that, and `cmd 'difficulty peaceful'`
removes the monsters.

`cmd` types a console command through a named pipe that only the user
can write, for example `tools/mcserver.sh cmd 'gamemode survival nnnix'`.
`tools/mcprobe.py --status HOST` pings the server; `--join HOST
--capture FILE --events FILE` logs in from the computer and saves
everything the server sends.

## Source layout

| File | Role |
| --- | --- |
| `bin/vox.c` | Connection, login, physics, digging and placing, inventory and windows, chat, HUD, the gray display loop, `/home/vox.log` |
| `bin/vox_proto.c` | The protocol reader: takes the server's bytes in pieces of any size and keeps no packet in RAM |
| `bin/vox_world.c` | The block window, block classes, the near-detail cells and the ray caster |
| `bin/vox_render.c` | The picture: rays, shading, textures, the atlas tile cache |
| `bin/vox_store.c` | The terrain cache in flash |
| `bin/voxsetup.c` | The address form, a separate program that starts `/bin/vox` |
| `bin/vox_classify_table.inc`, `vox_models.inc`, `vox_extra_boxes.inc` | Generated tables (`tools/mkvoxclass.py`, `mkvoxmodel.py`, `mkvoxboxes.py`) |
| `tools/mkvoxt.py`, `voxresource.py`, `mkvoxmob.py` | Build the optional atlas and mob catalogue |

Vox needs nearly all of Standard's program flash, so the address form is
its own program: the launcher opens `/bin/voxsetup`, which runs
`/bin/textinput` for each field and then starts `/bin/vox`. `vox` without
an address hands over to `voxsetup`.

## The reader

`vox_proto.c` describes each packet as a short list of steps (a VarInt,
a few bytes of fields, bytes to skip, or a section's 8,192 block bytes).
What a step does not need is skipped by the packet's length, so a
125 KB Map Chunk Bulk passes through in a few hundred bytes of state.
Block words go to a callback as they arrive. Doubles become 1/256 block
and floats 1/65536 turn using integer arithmetic only. A request for
encryption or compression ends the stream.

The callbacks only record what has to be answered. Replies, file writes
and display writes happen after `vp_feed()` returns, because system calls
run on the program's own stack and nesting them under the reader
overflowed it on the board.

`tests/host/test_vox_proto.c` feeds a synthetic stream (and a local
capture, if given) in pieces of many sizes and compares its event lines
with those of `tools/mcprobe.py`.

## The world window

`struct vw` holds 32 × 32 blocks across and 12 high (4 below the feet,
8 from them up), two bits each: air, dark solid, light solid, liquid.
Addressing is modulo 32, so stepping aside by 8 blocks only clears the
strip it moves onto. The window keeps the player 12 to 20 blocks from
its sides and the feet 2 to 6 blocks above its bottom; a larger move
reloads it from the cache.

Near the player an 8 × 8 × 8 rolling window keeps nine bits per cell for
exact shapes: slabs, stairs, fences, doors, panes, torches, redstone,
plants and more. The renderer, aiming and collision all use them; farther
away blocks fall back to the two-bit classes. `vw_class()` and the detail
codes come from `vox_classify_table.inc`.

## The renderer

Rays are cast through the window in Q12 fixed point with no division in
the inner loop. Level views share one horizontal direction per screen
column; pitched views (up to 88.6° each way) take reciprocals from a
table with interpolation (`vr_inv`). By default each ray covers 2 × 2
pixels; F3 (or `vox -q`) switches to 2 × 1. A frame scans the window only
up to its highest occupied layer, so upward rays and sky rows stay short.

Faces are shaded by direction and block class into seven tones: four
levels and a checkerboard between each pair. Edges are drawn black.
Faces close to the player carry 8 × 8 textures: built-in ones by class,
or tiles from an optional atlas, four common tiles in RAM plus up to four
more loaded on demand. Mobs are gray boxes of their catalogue size,
depth-tested against the terrain; at most four are tracked.

## Four shades on the LCD

The view uses the method in [LCD grayscale](GRAYSCALE.md): the panel scans
at 95 Hz and a new one-bit picture goes out every 10,549 µs in a
three-phase cycle, with each pixel's phase offset by an 8 × 8 Bayer cell.

On Standard, Vox hands the world pages to the kernel with
`sys_lcdscan()`. TIMER1 then writes the latest complete pair of planes
for each page at every phase, even while the game waits for flash or the
network; the game publishes a page only after both planes are ready. The
text pages (HUD, belt, chat, menus) stay on the foreground path:
`pump()` shades them for the timer's current phase. The Diagnostic
firmware leaves the timer scan out (`sys_lcdscan()` answers `ENOSYS`), and
Vox then writes every page from `pump()`, called between the renderer's
columns and while waiting for data. In that mode a long flash operation
leaves one phase on screen and the schedule restarts; `/home/vox.log`
counts these as `gray late`.

## The terrain cache

The server sends a column only once while it is in view, so Vox keeps
every column in flash to move the window over ground it was not over when
the column arrived:

- Columns of one section are records in the shared `/.nnvoxa`; others,
  and those written back, are files `/.nnvoxc00` to `/.nnvoxc77`
  (64 slots keyed by coordinates modulo 8, so a 7 × 7 view never
  collides). A section takes 1,024 bytes.
- Exact near-player codes go in `/.nnvoxd/`, one file per column. Where the
  flash has more than 1,120 KiB free at launch, all of them (nine bytes per
  eight blocks), for 480 KiB at most. For the other columns, only the groups
  of eight blocks with a shape in them, such as grass, a torch or a slab: a
  few KiB, at most two flash blocks. Shapes beyond that are seen as whole
  blocks, or not at all if they are plants.
- A block change is added at the end of its column's file of codes, four
  bytes each, and read back over what comes before it. Changes wait in the
  renderer's memory (`vr_spare()`), free between frames, until `vs_late()`.
- Block changes inside the window mark the column dirty; it is written
  back to a temporary file and renamed over the old one before the window
  moves. A failed write invalidates that column.
- Block changes outside the window (another player's) wait in a list of 24
  in RAM. They go into the window when it covers them; when fewer than 8
  places are free, whole columns are written, and a read from the socket
  takes no more changes than there are places. When 64 or more blocks of a
  column change in one tick, the server sends its sections again instead;
  of those only what the window covers is kept.
- Slots are keyed in RAM: a byte each, and the up to four 8 × 8 column areas
  a 7 × 7 view can touch. A new connection or dimension starts empty, and
  columns the server unloads are removed.

Loading reads the player's column first and services the display between
the others. `voxsetup` removes the caches of earlier versions
(`/home/.vox-v2`, `/home/.vox-detail`) once.

## Network budget

While playing, `receive()` reads for up to 12 ms per frame, or 50 ms when
at least 1 KiB is waiting; while loading it reads for up to 400 ms. Vox
holds the startup screen until all 49 columns of the 7 × 7 view have
arrived, and gravity waits for the player's own column. The server moves its
view only after 8 blocks, so the view may be centred one column beside the
player's. While playing, the player stops at the edge of a column that has
not come yet.

## Standing and mining when the window is wrong

The exact shapes near the player can be missing: not read back yet, more than
a file holds, or dropped when a whole section came again. So:

- Up to 0.6 blocks inside the floor, the player is lifted onto it. The server
  allows 1/16 and otherwise puts the player back on every tick.
- Put back up less than a block, the player stands there (`me.held`) until
  they leave the cell, jump, or a block in it changes.
- Partly inside a block, the player can move sideways and up, not down.
- Mining starts at once with an estimate, from the exact code or else from
  the place: four blocks of soil, then stone. The server's answer corrects
  it, but can be tens of seconds behind when new terrain is coming.
- When the time is up the block goes at once. An answer to the start that
  comes later is dropped (`ui.gone`); a second one means the server does not
  agree and puts the block back. "Done" sent too early does no harm: the
  server then finishes the block by itself.

## Memory and size

Free heap while Vox runs is about 120 bytes at its lowest, with both files of
a column open. The second takes 224; without room for it, columns are kept without exact
shapes, and without room for the first Vox stops with "World cache write
failed". Compare `llvm-size build/bin/vox.elf` before and after a change:
every byte of data or BSS comes from there. The simulator does not have this
limit: check on the board that `/.nnvoxd` holds files while Vox runs.

Vox runs with a 1,280-byte task stack. `make standard` fails if Vox and
the Telnet transport do not fit in XIP together; `make size-standard`
reports the slot, text, data and stack of every program for the current
toolchain (sizes differ between LLVM versions). `make test-vox-stack`
checks the deepest ARM call chain against the stack. Start Vox from the
launcher or with `launch vox` so the shell's RAM and XIP slot are free.

## Tests and measurements

`make host-test` runs Vox without a board: the protocol reader, the
window and renderer (reference hashes of rendered pixels), the cache on a
simulated flash, the mob catalogue, and simulator runs of the whole client
against a loopback protocol-47 server (`tests/host/test_vox_*.py`). With
`make build/host/sim_vox`, `tests/host/vox_orientation_gallery.py` and
`vox_cutout_gallery.py` save real 128 × 64 frames of test scenes.

To measure on the board, record a join with `tools/mcprobe.py --join
HOST --capture build/mc/capture.bin` (all 49 columns), then run
`python3 tools/voxbench.py BOARD_IP build/mc/capture.bin` with Vox
installed and no other sessions. It starts Vox through Telnet, replays the
capture to it, lets the player stand for `--seconds` (default 24) and
reports the frame rate from `/home/vox.log` and the lowest free heap.
These are frame-counter averages, not optical measurements of the panel.
