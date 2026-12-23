# A 3D Minecraft client for the board: version choice and plan

## Survival client on the NU-LB_002

Vox is a protocol 47 client. A Java server runs the world, and the board
renders the view in grayscale. For current behavior, see
[controls and limits](USER_ENV.md#vox-a-minecraft-18-client). The planning
notes and earlier measurements below describe their respective revisions.
Their old profile names, "standard" and "compact", correspond to today's
Diagnostic and Standard, respectively.

Use `make standard` to build Vox and check that its slot fits, or
`make size-standard` to report the current XIP budget. For comparison,
the 2026-12-14 run used 105,136 B of firmware and fit its 22,016 B Vox slot
into 25,600 B of XIP, with 3,584 B left. Data and BSS were 5,176 B, plus a
1,024 B task stack. These measurements describe that build, not the current one.
`make flash-standard` installs Standard firmware. The game's programs are
[installed separately](USER_ENV.md#installing-vox). The autopilot (`vox -a`), the
timing report and the `/home/.vox-v2` files mentioned below belong to the
plain client that the present one, with detailed blocks and mobs, replaced.

Window 0 uses a 36-entry array of five-byte stacks. A streaming NBT
skipper shares scratch storage with the chat and bulk readers and caps
nesting at 16. The server confirms hotbar swaps. Slot updates replace
predictions, and rejected transactions are acknowledged. No creative
inventory injection is used. The client sends start, cancel and finish
digging actions with a fixed delay. Server responses determine the result.

In the live join test on the NUC140, the final build received 3,147 KiB
and 49 columns in a 61-second run, rendering 217 frames including startup
(3.5 frames/s). The minimum free heap was 848 B. Gravity now waits for
the full spawn column. The idle test logged zero window moves after this
change. A Nu-Link snapshot showed scanning enabled with digit masks
07 82 07 82 (20 HP and 20 food). The server ended the test session.

The client polls input during chat and inventory display, suppresses
movement keys while editing and keeps receiving world and status packets.
The unused standard input descriptor holds the seven-segment device so
the client can still have two column files open. Display writes and socket
replies occur after the protocol callbacks return.

`make host-test` includes a loopback server exercising the actual simulator,
including a tagged item crossing packet feeds, a fractional health value,
a rejected transaction, keyboard editing and a respawn request. Optional replay of a local capture is described in
[the testing guide](OPERATIONS.md#tests-without-or-with-a-board).

## 1. What the board could give the client in the original plan

| Resource | Available to one program | Consequence |
| --- | --- | --- |
| Code | **16.5 KiB** of APROM with the standard firmware or **25 KiB** with `make compact` | The hardest limit. The protocol, renderer, physics and UI must fit, or the firmware must shrink |
| RAM | 12.9 KiB heap, about 7.7 KiB free with the launcher. `launch` frees the shell's share. `slide` runs in about 4.1 KiB | No chunk storage. Only a small voxel window, the frame and the parse state fit |
| CPU | Cortex-M0, 50 MHz, no FPU, no divide instruction | Fixed-point only. Divisions are software calls and must stay out of inner loops |
| Network | W5500 hardware TCP. A socket gets 2 or 4 KiB of the chip's buffer. About 600 KiB/s measured (PLAN.md) | The chip buffers TCP, so a slow reader only slows the server. Every byte the server sends must still be read and parsed |
| Display | 128x64, 1 bit. Writing a frame takes 4.6 ms. The crystal smears above about 20 frames/s. Stable gray is not proven (GRAYSCALE.md) | Shade faces with dither patterns. 5 to 10 frames/s is enough |
| Input | Keypad 1-9, SW_INT, VR1 (ADC7). USB keyboard and mouse via CH9350 later | Movement on the keypad, looking up and down on VR1 |
| Storage | 2 MiB SPI flash (littlefs, about 50 KiB/s write), USB drive (CH376S) | A chunk cache that does not fit in RAM can go to a file (phase 7) |

## 2. Which protocol version

What matters on this board: no mandatory compression, because inflate needs a
32 KiB window and the board has 16 KiB of RAM. A short login. A chunk format
that can be parsed as a stream. Block IDs that map to "solid or not" with a
small table. As little code as possible.

| Version | Protocol | Fits? | Why |
| --- | --- | --- | --- |
| Classic, Alpha, Beta 1.7.3 | old | **No** | Level and chunk data always arrive zlib/gzip-compressed. The inflate window alone is 32 KiB |
| **1.8.x (1.8.8 / 1.8.9)** | **47** | **Best** | Compression has been switchable since 1.8: `network-compression-threshold=-1` sends everything raw. Offline login is Handshake, Login Start, Login Success. Chunks are raw 16-bit `blockId << 4 \| meta` per block, all sections' blocks first and then light, so the light can be skipped. A 256-entry table classifies blocks. Very widely documented and implemented |
| 1.9 - 1.12.2 | 107 - 340 | Possible | Palette sections in packed longs, entries crossing long boundaries, teleport confirmation and more packets. Chunks are about half the size, but there is more code |
| 1.13 - 1.20.1 | 393 - 763 | Hard | "The flattening": thousands of block-state IDs (a table in flash), NBT heightmaps in each chunk packet, light in separate packets from 1.14, biome palettes from 1.18 |
| 1.20.2 - current (26.x) | 764+ | No | Adds a configuration phase with large NBT registry data and known packs before play starts. The code would not fit in 17 KiB |

**Choice: protocol 47 (1.8.x).**

Two ways to run the server on the Mac:

- **A (recommended to start): Paper 1.8.8**, last build 445 (2021). It needs
  Java 8; Paper's docs recommend Java 8 for 1.7.10-1.11. It speaks protocol
  47 natively, with no translation layer, so bugs on the board are bugs on
  the board.
- **B (later, optional): current Paper with ViaVersion + ViaBackwards +
  ViaRewind.** ViaRewind lets 1.8.x clients join newer servers; release
  4.2.0 lists Paper 1.8-26.3. It needs a newer Java. Blocks that 1.8 lacks
  arrive as substitutes.

Server settings for development (`server.properties`):

```
online-mode=false                  # offline: no Mojang login, no encryption
network-compression-threshold=-1   # no zlib on any packet
level-type=FLAT                    # one 16-block section per column while developing
view-distance=3                    # Paper 1.8.8 logs "View Distance: 3" (7x7 columns)
allow-flight=true                  # the client's own physics must not get it kicked
spawn-protection=0
max-players=4
gamemode=creative                  # spectator for the first movement tests
```

Running any server requires accepting the Minecraft EULA (`eula.txt`).
The server jar, Java and world stay outside the repository (`build/mcserver/`).

## 3. Data volume and memory

1.8 chunk data per 16x16x16 section: blocks 8192 B, block light 2048 B,
sky light 2048 B (overworld). Each full column adds a 256 B biome array.

| World | Sections a column | Per column | 7x7 columns (view distance 3) at join |
| --- | --- | --- | --- |
| Superflat | 1 | about 12.5 KiB | about 600 KiB |
| Normal terrain, sea level | about 5 | about 60 KiB | about 3 MiB |

At join the board must read all of it, at perhaps 300-600 KiB/s: 1-2 s
superflat, 5-10 s normal. Only the blocks are decoded. The light is read
and thrown away.

RAM plan (program heap):

| Part | Size |
| --- | --- |
| Voxel window around the player: 32x32x16 blocks, 2 bits each (air, solid A, solid B, liquid) | 4096 B |
| Frame buffer (1 bit) | 1024 B |
| Packet reader: VarInt state, current field, a 128-byte scratch for short fields | about 200 B |
| Chat lines (2 lines, stripped of JSON) | about 64 B |
| Stack | about 1 KiB |
| **Total** | **about 6.4 KiB** |

The server never resends a column the client already has. Leaving the window
means losing that data. Phase 7 handles this with a cache in a file.

## 4. Phases

Each phase ends with something that runs and has been tested.

### Phase 0: server on the Mac (done 2026-12-14)

- Java 8: Azul Zulu 8.0.514 JRE for macOS aarch64, the tar.gz (no
  installer, no sudo), unpacked to `build/mcserver/` with `jre` linking to
  it; SHA-256 checked against Azul's metadata API. The Homebrew casks are
  .pkg installers that need an administrator password.
- Paper 1.8.8 build 445 (19,520,829 B) from PaperMC's v3 API
  (`fill.papermc.io`; the v2 API is shut down), SHA-256 checked.
- The user accepted the Minecraft EULA. `tools/mcserver.sh start|stop|
  status|log|cmd` runs it in the background from `build/mcserver/server`
  (world, settings, `console.log`), writes the settings above with also
  peaceful difficulty and no animals or NPCs; `cmd` types a console
  command (`tools/mcserver.sh cmd 'gamemode 3 NAME'`, see phase 1 for how).
  It starts in about 3 s.
- `tools/mcprobe.py --status 192.168.2.224`: "PaperSpigot 1.8.8 (protocol
  47)". From the board, `wget http://192.168.2.224:25565/` connects (the
  server then drops the non-Minecraft request). The Mac's firewall is off;
  if it is turned on, Java needs to be allowed incoming connections.

Notes from a second opinion (ChatGPT, 2026-12-14) taken into the plan:

- Start with **1 bit a block** (air or not): 32x32x16 is then 2 KiB, and
  2-bit classes come when collision needs liquids and plants.
- Positions are IEEE 754 doubles and angles floats, and the SDK has no
  floating point helpers: convert between them and fixed point with
  integer bit operations (sign, exponent, mantissa shifts), in both
  directions.
- Use sin/cos and reciprocal tables and Bayer dithering in the renderer;
  no division inside the ray loop.
- PrismarineJS `minecraft-data` (`data/pc/1.8/protocol.json`) is a
  machine-readable protocol 47 definition to check packet fields against.
- Its "24 KiB for NXE programs" predates the launcher; at this stage,
  `make size` reported 17 KiB.

### Phase 1: protocol on the Mac first (Python, then C) (done 2026-12-14)

- `tools/mcprobe.py --join HOST`: offline login, Keep Alive replies,
  teleports confirmed with Position And Look (0x06), a position (0x04)
  every second, and every received byte saved (`--capture`). The decoder
  writes one line per event (`--events`); the format is in its docstring.
  `--decode` reruns it on a capture, `--synth` writes a made-up stream with
  the edge cases.
- `tools/mcserver.sh` no longer uses RCON (Paper 1.8 bound it to every
  interface): `cmd` writes to the server's console through a named pipe
  (mode 600) and shows what it printed.
- Packet fields were checked against PrismarineJS minecraft-data's 1.8
  `protocol.json` and the 1.8 branch of Minecraft Console Client's chunk
  reader (`Protocol18Terrain.cs`); their code is not used.

What the real server sends (Paper 1.8.8, superflat, view distance 3):

| | |
| --- | --- |
| Join | 615,887 B in total, nearly all in five Map Chunk Bulk packets of 10, 10, 10, 10 and 9 columns, 125,543 B each |
| A column | one section (the four flat layers, 1024 blocks not air) |
| Block words | little-endian 16-bit `id << 4 \| meta`, y-major then z then x; all the column's sections' blocks first, then their block light, sky light (overworld), and the 256 biome bytes when ground-up |
| Small edits | Block Change (0x23), e.g. grass turning to dirt (`3 << 4`) under placed stone |
| Large edits | `fill` of 1,642 blocks: the whole column again as Chunk Data (0x21, ground-up, sections 0-2) |
| Other packets at join | Update Time (0x03) every second, Player List, abilities, inventory, world border, plugin channel: all skippable |

So the client must take a column it already has again (replace it), and
read packets of 125 KB without holding them.

- `bin/vox_proto.c`: the C reader. A packet is a short program of steps,
  each asking for a VarInt, up to 33 bytes of fields, bytes to skip or a
  section's 8192 block bytes; what is left of a packet afterwards is
  skipped by its length. Blocks go to a callback in whole words as they
  arrive (a word split between two reads is joined). Doubles become 1/256
  block and floats 1/65536 turn with 32-bit integer arithmetic.
- `tests/host/test_vox_proto.c` (in `make host-test`): the made-up stream
  and, when present, `build/mc/capture.bin` fed in pieces of 1, 2, 3, 7
  and random sizes must give exactly mcprobe's event lines (section lines
  carry a CRC-32 of the blocks), plus conversion cases at the edges.
  Changing one expected line makes it fail.
- Size on the board: **2.4 KiB at -Oz** (3.1 KiB at -Os), 292 B of state.
  It needs only `__aeabi_uidiv` and `__aeabi_memclr4`, which programs
  already get from `sdk/crt0.c`.

### Phases 2-6: what was built (2026-12-14)

| File | What | ARM size (-Os) |
| --- | --- | --- |
| `bin/vox.c` | Connecting, login, answers (Keep Alive, teleports), physics, breaking and placing, the status line, `/etc/vox`, the autopilot (`-a`), `/home/vox.log` | 4.5 KiB |
| `bin/vox_proto.c` | The phase 1 reader | 3.1 KiB |
| `bin/vox_world.c` | The window, block classes, the ray caster | 1.3 KiB |
| `bin/vox_render.c` | The picture | 0.8 KiB |
| `bin/game.c` | The games' keys and picture (shared) | 2.4 KiB |
| `sdk/crt0.c` | Program start and the firmware's library calls | 0.8 KiB |
| | **`vox.nxe`: text 11.7 KiB** (17 KiB available; linked, with unused sections dropped), data and bss 5.6 KiB, stack 1 KiB | |

Decisions and findings:

- **Window:** 32 x 32 blocks, 15 high (5 below the feet, 10 above), 2 bits a
  block: air, dark solid, light solid, liquid (3,840 B). Since the gray view
  (docs/VOX_GRAY_PLAN.md) it is 12 high (4 below, 8 above; 3,072 B). A 256-entry table
  (64 B) classes the 1.8 block ids. Addressing is modulo 32, so the window
  moves (in steps of 8, keeping the player 12-20 blocks from its sides)
  without copying. (Until phase 7 the strips it moved onto got the profile
  of the last column seen at its centre: exact on superflat only.)
- **Renderer:** a ray per pixel (128 x 64), grid traversal in Q12 fixed
  point. Until 2026-12-14 looking up and down sheared the picture
  (y-shearing), so a column of pixels shared one horizontal direction and a
  row one vertical slope (128 + 2 x 128 divisions a frame), but that only
  looked right from 14 degrees up to 30 down. The camera now pitches to
  88.6 degrees either way: level, the divisions are as before; pitched, two
  a pixel, by a 450-byte reciprocal table with interpolation (vr_inv, within
  3/10000), which keeps a frame at about 120 ms against 190 by division. Faces are shaded by direction and class with a
  4x4 Bayer dither; edges are dark lines about a pixel wide, wider where a
  face is seen aslant; fog lightens beyond 14 blocks. VR1 sets the slope
  (about 37 degrees up and down).
- **Physics:** the real client's numbers per 50 ms tick (walk 4.3 blocks/s,
  jump 0.42, gravity 0.08, drag 0.98), box 0.6 x 1.8, collision per axis
  against the window. Nothing moves until the column under the player has
  arrived. Position and look go out each tick they change, else once a
  second.
- **Breaking and placing:** a ray from the eyes along the cross, 4 units.
  Breaking sends Player Digging (start), which creative mode completes at
  once; placing sends Block Placement against the face hit. At join a
  Creative Inventory Action puts stone in the first hotbar slot, which is
  what the server places. Both change the window at once; the server's
  Block Change confirms. Checked: a second client saw the changed columns.
- **The stack:** a program's system calls run on its own stack, so sending
  from inside the reader's callbacks (the kernel's socket code on top of the
  reader) overflowed it (`/proc/crash`: "stack overflow vox"). The callbacks
  now only note what to answer; `answer()` sends after the reader returns.
- **RAM:** `launch` allocates the program while the telnet shell still holds
  its memory (7,136 B free), so vox must fit beside one telnet session: the
  window went from 16 to 15 blocks high, the bulk table from 16 to 10
  entries (Paper and vanilla send at most 10 columns a packet), and buffers
  shrank.
- **Testing without hands:** `tests/host/game_sim.c` now has real TCP
  sockets (time follows the real clock while one is open, and what arrives
  is kept in `DIR/net.bin`), so `build/host/sim_vox` plays against the
  server on the Mac and saves PBM screenshots. `tests/host/test_vox_world.c`
  (in `make host-test`) checks the window, the classes, the ray caster, a
  captured join filling the window, and renders a made-up scene. `vox -a
  SECONDS` (autopilot) walks a square, jumps, breaks and places by itself.

Measured on the board (Paper 1.8.8, superflat, view distance 3):

| Run | Result in `/home/vox.log` |
| --- | --- |
| `launch vox -a 30` | autopilot done; 954 KiB, 77 columns, 162 frames in 31 s, 5.2/s |
| `launch vox -a 40` | autopilot done; 1310 KiB, 105 columns, 190 frames in 40 s, 4.7/s |
| Launcher, server `tp`, then `kick` | kicked by the server; 612 KiB, 49 columns, 128 frames in 30 s, 4.2/s |
| Launcher, keypad 2 held through diag, then `kick` | kicked by the server; 610 KiB, 49 columns, 102 frames in 21 s, 4.6/s |
| `launch vox -a 30`, final build | autopilot done; 738 KiB, 60 columns, 184 frames in 31 s, 5.9/s |

The server logged no movement warnings ("moved too quickly", "moved
wrongly") in any run. A join is about 610 KiB and the window is drawn within
a few seconds of logging in.

First test by the user (2026-12-14), and what changed:

- The picture was empty but for the status line and the cross, at 2.1
  frames/s. VR1 sends its position when a program opens the input, and it
  stood at about 3443; vox took that as a look upwards of slope 0.51, while
  the screen spans only 0.49 either side of the look, so every row looked
  above the horizon (and rays into the sky cross the whole window, hence
  the slow frames). Now the knob counts only once it is turned, with its
  middle level, and the look is limited to slope 0.24 up (the lowest row
  still meets the ground within about 8 blocks) and 0.59 down.
- The mouse did nothing: there was no mouse look. Now it turns and tilts,
  its left button breaks and the right one places (game.c gained
  `game_mouse_dx` and `game_mouse_buttons`).
- Walking into a step one block high now jumps onto it.
- The keyboard: in that session the CH9350 sent 6,871 bytes, 978 mouse
  frames (7 bytes each, 6,846) and about two keyboard frames, so keys did
  not reach the board; the server saw the player stand still.

Normal terrain (2026-12-14): in the simulator vox joined a server with the
default generator: 3,570 KiB, 56 columns, 296 sections, all decoded, spawn
at y 73 among hills and trees. Without phase 7 it was right only near where
it joined (see the window above). Leaves count as dark solid blocks, so
forests are dark masses. Since phase 7 the one server (`tools/mcserver.sh`,
port 25565) has the default terrain; the superflat world was deleted.

Open:

- One launcher run (the first after flashing) ended with "bad stream" after
  491 KiB and 40 of 49 columns: the reader got a zero length or an overlong
  VarInt. Diag key presses and a `tp` had been sent during it. The same
  steps did not repeat it, and the W5500 driver already reads the received
  size until two reads agree. Cause unknown.
- In the launcher, the first keypad press after a telnet session ended
  started nothing twice; the second did.
- The diag service has no RAM while vox runs, so it cannot press keys or
  read the screen then.
- Phase 6 rest: the chat line and other players. They need RAM that vox
  does not have beside a telnet shell; from the launcher alone there is
  more.

## Phase 7: what was built

Each full column the server sends can use one of 64 fixed files in
`/home/.vox-v2`: a two-byte section mask followed by 1,024 bytes per section.
The window and the file both use two bits per block, so a layer copies
in bytes (`bin/vox_store.c`, `vw_layer`). Slots match coordinates modulo
eight per axis, so the server's whole 7 by 7 view (view distance 3, the
least it allows) has no collisions. With four per axis, columns 4 apart
replaced each other: a column still needed after a step could be lost for
good, because the server sends each column only once while it is in view.
The coordinates are recorded in RAM; unload, connection or dimension change
clears them, and the next flush removes those files. Reopening the game
removes only its fixed slot and staging files, and skips cache writes if free space is below
384 KiB after cleanup. This is an admission check, not a reservation.
The obsolete `/home/.vox` directory is untouched.

- **The window moves up and down now:** it keeps the feet 3 to 8 blocks
  above its bottom; going higher or lower reloads it from the files
  (`vw_moves`, `vw_reset`). A step aside (8 blocks) loads only the columns
  of the strip it moves onto (`vw_follow` returns them as a mask). Columns
  not yet in flash are air until they come.
- **Changes are written back:** blocks broken or placed, and the server's
  block changes inside the window, mark the column; before the window
  moves, marked columns are copied to `/home/.vox-v2/new` with the window's
  part, which is then renamed over the old file (littlefs copies a file
  written in the middle anyway). Failed writeback makes the slot invalid.
  An unchanged block class does not mark the column dirty. A delta log
  would add metadata and recovery work; measure SPI Flash writes before
  changing the format. Block changes the server sends for ground
  outside the window are not kept (in a test, lava flowing in a cave at
  y 15 while the player was at y 73).
- **No file work inside the reader's callbacks:** they pack the blocks (16
  bytes a 128-byte read) and note the column; `vs_flush` writes after
  each `vp_feed`. The window moves only from `play()` itself: a `rename`
  puts two 64-byte paths and two requests (about 300 B) on the program's
  stack, and called under the reader and the answers it overflowed the
  1 KiB stack twice ("stack overflow vox 952").
- **RAM:** the 2 KiB stack-free budget beside a telnet shell is gone; to fit
  (5,740 B of data, 116 more than before; 5,828 did not load), the packets
  are made in `rx` (no `tx`), the window lost the profile, and the unload
  list is 2 long. A per-pixel division instead of the row table (256 B) was
  tried: 400 ms a frame instead of 200.
- **Receiving:** 40 ms per frame held the join to 10-40 KiB/s. The benchmark
  below used up to 150 ms per frame while playing and 400 ms while loading.
  The board took about 125 KiB/s while reading. The current play budget is
  12 ms, extended to 50 ms if at least 1 KiB is queued. Loading still gets
  400 ms. The client checks the budget after each read and its processing.

Checked: a script (`checkstore.py`, kept out of the repository) decoded the
simulator's capture of the stream with `tools/mcprobe.py` and compared
every file block by block, with the server's block changes applied: 49
files equal. In the simulator a pit dug, a teleport 50 blocks away and back
showed the pit again. On the board (autopilot 90 s on hills): 3,815 KiB,
59 columns, 257 frames, 2.7 frames/s; drawing 41.4 s, network 33.7 s,
files 14.7 s, 77 window moves 12.8 s (166 ms each); 46 files, 370 KiB of
flash; stack peak 832 of 1,024 B.

Open: a window move is a pause of about 0.17 s; the frame rate on hills is
half that on superflat (rays go further between blocks); writing the
column files costs about 15% of the time while columns come.

## Memory budget after phase 7

Historical measurements before adding survival and the seven-segment driver. XIP slots include the 32-byte slot header
and round up to 512-byte pages. The figures assume Vox runs alone.

| Bytes | Phase 7 | Optimized, standard | Optimized, compact |
| --- | ---: | ---: | ---: |
| Firmware | 113536 | 113536 | 110568 |
| Total XIP | 17408 | 17408 | 20480 |
| Vox text | 15020 | 13764 | 13764 |
| Vox slot | 15360 | 13824 | 13824 |
| XIP remaining | 2048 | 3584 | 6656 |
| Vox data + bss | 5740 | 4452 | 4452 |
| Vox stack reservation | 1024 | 1024 | 1024 |

- The 128-byte receive buffer doubles as one LCD page after packet handling
  and file I/O. Each page uses eight row reciprocals. This removes the full
  framebuffer and 64-row table. Motion can show a partial refresh between
  pages. Resolution and the 32 × 32 × 15 window are unchanged.
- The reader shares its field buffer with login text and packed bulk headers.
  Column writes batch at least 64 bytes except for the final write. Ray
  traversal retains the original corner ordering. Five fixed views have
  byte-level reference hashes in `make host-test`.
- `make size-diagnostic` and `make size-standard` report the current figures.
  Only Standard drops the diagnostic benchmarks, scheduler demo, raw flash dump
  and fault tests. See [build instructions](../README.md) for flashing either profile.

With a trusted local, uncompressed join capture from `tools/mcprobe.py`, an idle
board, and the chosen `/bin/vox` installed, run this from the Mac.

```sh
python3 tools/voxbench.py 192.168.2.214 build/mc/capture.bin
```

The tool clears the heap low-water mark and starts Vox via Telnet `launch`.
It accepts the board's connection on a temporary local port, sends the saved
server stream and discards player actions. The player stands still. After
`--seconds` it closes the connection and divides the frames Vox logged by
the time since the stream was sent. The capture must have all 49 columns.
Vox clears its usual temporary
column cache and appends to `/home/vox.log`. Keep other sessions closed.

A 615,887-byte superflat capture with 49 columns and 24 seconds of autopilot
left 128 B minimum free heap on the original build and 1,432 B on each of
three compact runs. Rates including launch and loading were 2.1 frames/s
originally and 2.2, 1.9 and 2.0 frames/s on compact. Autopilot depends on
timing. These results measure memory headroom and give no evidence of a
sustained speedup. The heap minimum includes transient allocations and
will vary with other services. Leave a margin for loading and test again
with survival packets before budgeting all of it for inventory or chat.

### Phase 2: headless client on the board

- `vox HOST [NAME]`: connect, log in, answer Keep Alive, follow the
  server's Player Position And Look (0x08) and send position (0x04/0x06).
  The LCD shows text: position, columns received, KiB/s, free heap.
- Open **Games > Vox** and use the board keypad or a keyboard to set the
  server address. An optional `/etc/vox` line supplies the defaults.
  See [the current connection controls](USER_ENV.md#vox-a-minecraft-18-client).
- Measure join time, throughput, RAM peak, code size.
- **Gate:** if the code budget is clearly exceeded at this point, decide
  before going on: shrink the firmware (a build option that leaves out
  kernel features the client does not need, freeing APROM for XIP), or
  move part of the work to a Mac-side helper (section 5).

### Phase 3: world window

- Fill the 32x32x16 2-bit window from the chunk stream, centred on the
  player, with the vertical range following the player's feet.
- Block classes from a 256-entry table generated from the 1.8 block list
  (air, liquids, plants and other non-solids, dark solids, light solids).
- Apply Block Change (0x23) and Multi Block Change (0x22).
- Host test: the window from a capture equals the Python decode's slice.

### Phase 4: 3D renderer (host first, then the board)

- A grid ray caster (DDA) in fixed point: one ray per pixel column pair at
  first (64x64 or 64x32 rays, doubled), up to 16 blocks.
- The face hit (top, side X, side Z) chooses a dither pattern. Distance
  fades to lighter patterns. A crosshair and a 1-line status bar.
- Developed with the existing host game simulator (PBM screenshots), then
  on the board. Target: 5 frames/s or more at 64x32 rays, 8192 rays as the
  stretch goal.

### Phase 5: moving

- Spectator mode first (no collision on the server side): keypad 8/2
  forward and back, 4/6 turn, 7/9 strafe, VR1 looks up and down, 5 up, 3
  down.
- Then creative and survival: gravity, jumping, collision against the
  window, `onGround`, and server corrections (0x08) applied instantly.
- Done when: walking around the superflat world for 10 minutes keeps the
  connection and does not get kicked.

### Phase 6: interacting

- Break the block under the crosshair (Player Digging 0x07, creative
  instant break first). Place a block (0x08 Block Placement) from a fixed
  hotbar slot.
- Chat display: the last message, JSON reduced to its text.
- Other players and entities as simple markers (Spawn Player 0x0C, Entity
  Relative Move 0x15), if code space allows.

### Phase 7: beyond the window (done, see "Phase 7: what was built")

- Cache every column the server sends in a compact form in flash. Reload
  the window from it when the player moves.
- Optional: the modern server with ViaVersion/ViaBackwards/ViaRewind,
  USB keyboard and mouse, 2-level gray if GRAYSCALE.md finds a stable
  method.

## 5. Risks and fallbacks

| Risk | Effect | Fallback |
| --- | --- | --- |
| Code over 17 KiB | The program will not load | Shrink the firmware with a build option, drop features per phase, or a Mac-side proxy that turns the protocol into a compact one (the board then no longer speaks the real protocol, so this is the last resort) |
| Join floods (normal terrain, 3 MiB) | Slow join, Keep Alive late | Superflat or a small world; the parser must keep up and answer Keep Alive in between |
| Columns not resent | Black areas after walking | Phase 7 cache (done) |
| Server movement checks | "Moved too quickly" / "Flying is not enabled" kicks | `allow-flight=true`, spectator first, send positions every 50 ms like the real client |
| 1.8 documentation gaps | Wrong field layouts | Phase 1 verifies everything against the real server before C code |

## 6. References

- Protocol 47 is 1.8.x; wiki.vg's protocol pages, including per-version
  history, moved to minecraft.wiki when wiki.vg closed (2024-11-30).
- 1.8.1 chunk data notes from the server source:
  https://gist.github.com/JCThePants/a614dddfb82bb1f51b60
- Compression switch: https://docs.papermc.io/paper/reference/server-properties
- ViaRewind (1.8 clients on newer servers): https://hangar.papermc.io/ViaVersion/ViaRewind
