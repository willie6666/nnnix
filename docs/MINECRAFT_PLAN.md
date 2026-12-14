# A 3D Minecraft client for the board: version choice and plan

Created 2026-12-14. Status (2026-12-14): **phases 0-5 done, phase 6 in part, phase 7 not
started.** `vox` runs on the board: it joins the server on the Mac, draws the world in 3D at
4-6 frames/s, walks, jumps, breaks and places blocks, and starts from the launcher (Games >
Vox). Not done: chat on the screen, other players, and keeping columns beyond the window
(phase 7). Results are in "Phases 2-6: what was built" below.

Goal: a program on the NUC140 (working name `vox`) that connects to a
Minecraft Java Edition server running on the Mac, in offline mode, and
shows the world in 3D on the 128x64 LCD. It moves with the keypad and
VR1, and later breaks and places blocks. The server runs the game. The
board is only a client. It speaks the real protocol, uses no Mojang assets
and draws its own shaded blocks.

## 1. What the board can give the client

| Resource | Available to one program | Consequence |
| --- | --- | --- |
| Code | **17 KiB** of APROM above the 111 KiB firmware (`make size`: "XIP: 17408 B"). `slide` already uses 13 KiB | The hardest limit. The protocol, renderer, physics and UI must fit, or the firmware must shrink |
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
- Its "24 KiB for NXE programs" predates the launcher; `make size` now
  says 17 KiB.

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
  block: air, dark solid, light solid, liquid (3,840 B). A 256-entry table
  (64 B) classes the 1.8 block ids. Addressing is modulo 32, so the window
  moves (in steps of 8, keeping the player 12-20 blocks from its sides)
  without copying. The strips it moves onto get the profile of the last
  column seen at its centre, because the server never resends a column:
  exact on superflat, a stand-in elsewhere. Phase 7 would replace this.
- **Renderer:** a ray per pixel (128 x 64), grid traversal in Q12 fixed
  point. Looking up and down shears the picture (y-shearing) instead of
  pitching the camera, so a column of pixels shares one horizontal
  direction and a row one vertical slope: 128 + 2 x 128 divisions a frame
  instead of three per pixel. Faces are shaded by direction and class with a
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

Normal terrain (2026-12-14): `MC_WORLD=normal tools/mcserver.sh start` runs
a second server on port 25566 with the default generator. In the simulator
vox joined it: 3,570 KiB, 56 columns, 296 sections, all decoded, spawn at
y 73 among hills and trees. What it shows is right only near where it
joined: the window is 15 blocks high and 32 wide, the server does not send
a column twice, so hills more than 10 blocks above the join height are cut
off, and ground the window moves onto is filled with one column's profile,
which on hills is wrong. Leaves count as dark solid blocks, so forests are
dark masses. Doing it properly needs phase 7 (columns kept in flash), and a
window that can move up and down from it. Not yet tried on the board.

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
- Phase 6 rest: the chat line and other players. Phase 7: columns beyond
  the window. Both need RAM that vox does not have beside a telnet shell
  (about 250 B is left); from the launcher alone there is more.

### Phase 2: headless client on the board

- `vox HOST [NAME]`: connect, log in, answer Keep Alive, follow the
  server's Player Position And Look (0x08) and send position (0x04/0x06).
  The LCD shows text: position, columns received, KiB/s, free heap.
- Launch from the launcher (Games or Apps) with the server address from
  `/etc/vox` (one line), so no keyboard is needed.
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

### Phase 7: beyond the window

- Cache every column the server sends in a compact form (top 32 blocks
  around the play height, 2 bits each = 2 KiB a column) in
  `/home/vox.cache` or on the USB drive. Reload the window from it when
  the player moves.
- Optional: the modern server with ViaVersion/ViaBackwards/ViaRewind,
  USB keyboard and mouse, 2-level gray if GRAYSCALE.md finds a stable
  method.

## 5. Risks and fallbacks

| Risk | Effect | Fallback |
| --- | --- | --- |
| Code over 17 KiB | The program will not load | Shrink the firmware with a build option, drop features per phase, or a Mac-side proxy that turns the protocol into a compact one (the board then no longer speaks the real protocol, so this is the last resort) |
| Join floods (normal terrain, 3 MiB) | Slow join, Keep Alive late | Superflat or a small world; the parser must keep up and answer Keep Alive in between |
| Columns not resent | Black areas after walking | Phase 7 cache |
| Server movement checks | "Moved too quickly" / "Flying is not enabled" kicks | `allow-flight=true`, spectator first, send positions every 50 ms like the real client |
| 1.8 documentation gaps | Wrong field layouts | Phase 1 verifies everything against the real server before C code |

## 6. References

- Protocol 47 is 1.8.x; wiki.vg's protocol pages, including per-version
  history, moved to minecraft.wiki when wiki.vg closed (2024-11-30).
- 1.8.1 chunk data notes from the server source:
  https://gist.github.com/JCThePants/a614dddfb82bb1f51b60
- Compression switch: https://docs.papermc.io/paper/reference/server-properties
- ViaRewind (1.8 clients on newer servers): https://hangar.papermc.io/ViaVersion/ViaRewind
