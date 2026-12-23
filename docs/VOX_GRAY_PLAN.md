# vox in four shades, then textures: a plan

2026-12-14. grayshow looked very good on the board with the picked gray
method (docs/GRAYSYNC.md: 95 Hz scan, 10549 µs phases, SPI divider 1,
3-phase Bayer-offset cycle). This is how to bring it to vox. Measurements
below are for that revision; its "compact" build is now called Standard.

## What stands in the way

| Limit | Now | What gray needs |
| --- | --- | --- |
| RAM | bss 5,152 B (world 3,852, ui 480, vp 372, rx 128); minimum free heap 848 B in the survival test, about 1.4 KB on superflat | the two bitplanes, 2,048 B |
| Code | this build's vox text is 23,904 B against the 25,600 B compact XIP region | nngray4's show (~0.4 KB), texture data and lookup (~0.6 KB) |
| Time | a frame is about 200-285 ms of ray casting; `receive()` waits up to 150 ms | a phase written every 10.5 ms, whatever vox is doing |
| APROM | compact firmware + XIP leave about 300 B | so no kernel change if it can be avoided |

## Step 1: vox in four shades, no textures yet

- **Display loop in vox.** No kernel change: vox calls `nngray4_show()`
  (sdk/include/nngray4.h, or a trimmed copy) every phase. The work between
  phases is cut into slices of a few ms: the renderer does a page in four
  32-column pieces, `receive()` reads in short turns. Anything that blocks
  longer (flash writes while loading, a big chunk) only makes a phase late;
  the schedule restarts and the shades are off for a moment.
- **Rendering into the planes.** `vr_page()` writes 2 bits a pixel into
  the planes in place of the 1-bit page; the screen updates page by page,
  as now. HUD and hotbar pages go in as levels 0 and 3.
- **Shading.** A face's 0-16 darkness becomes one of 4 levels, with a 2x2
  checkerboard between neighbouring levels for 7 tones (as on grayshow's
  ramp) instead of the 4x4 dither. Edges stay black; fog goes lighter by
  level.
- **RAM.** The 2 KB has to come from somewhere, measured with
  `tools/voxbench.py`: the world window's height (15 layers; each is
  256 B), the 480 B of `ui`, or planes for the view pages only (1,536 B)
  with the two text pages kept at 1 bit (256 B). If none of that is enough:
  the view at half width (64x48 in gray, 768 B), which also renders about
  twice as fast.
- **Cost.** The phases take about 10-15% of the CPU, so frames/s drops a
  little (3.5 to about 3).

## Step 2: textures

- `shade()` already finds where on a face a ray lands (the two fractions it
  uses for the dark edges). That point picks a texel in a 16x16, 2-bit
  texture: 64 bytes a texture, in flash.
- Which texture, from the 2-bit class and the block above:
  - light block with air above: grass (grass top, dirt sides with a green,
    here light, fringe at the top);
  - other light blocks: planks/sand;
  - dark: stone/cobble;
  - liquid: water, its pattern moved a little each second.
- Textures only within about 11 blocks, where the edges are already drawn;
  further faces stay flat with fog, so far-off texels do not turn to noise.
- About 6 textures, 400 B of data and 200 B of code.

## Step 3, later: more kinds of block

The window keeps 2 bits a block (air, dark, light, liquid). More kinds
(logs, leaves, ore, sand apart from planks) need either a different split
of those 4 classes, chosen for looks rather than brightness, or a third
bit a block (+1,920 B, not likely to fit). Decide after steps 1 and 2.

## Order of work

1. Measure free RAM and XIP space with the current vox and `make compact`.
2. Step 1 on a new branch, with host tests (the renderer's reference
   hashes become 2-bit), then try on the board.
3. Step 2 once step 1 looks right.

## Step 1 as built (branch vox-gray, 2026-12-14)

- **The view is 64x48 in gray**, a ray for every two screen columns, 2 bits
  a pixel: 768 B (`view` in vox.c). Rendering takes half the rays it did.
- **RAM:** the world window went from 15 to 12 layers high (4 below the
  feet, 8 above, moving when the feet are less than 2 or more than 6 above
  its bottom), which frees exactly the 768 B. bss: 5,152 B before, 5,172
  after (the gray state, a counter and the renderer's hook).
- **Shading:** `shade()`'s 0-16 becomes 7 tones, `(shade * 6 + 8) / 16`:
  even tones are levels 0-3, odd ones a checkerboard of the two levels
  either side. Edges are black (level 3); lines that stand upright on the
  screen are drawn half as wide again, since rays are two pixels apart
  across.
- **Display:** `pump()` in vox.c writes pages 1-6 (only those showing the
  view) every 10,549 µs, the phases of nngray4.h, waiting out the last
  millisecond so the writes start on time. It runs after each rendered
  column (play() calls `vr_column` and then `pump`) and after each read from the server. The HUD, hotbar,
  chat lines and menus are written once when drawn; the panel keeps them.
  The crosshair is inverted in each phase's picture, so it stays 1 pixel
  wide. The panel scans at 95 Hz and SPI3 runs at 12.5 MHz from the start
  of play until vox ends.
- **Where it goes wrong:** anything that takes longer than a phase without
  a `pump()` (a window move with its file reads, about 0.17 s; writing the
  column files) leaves one phase's picture on the panel for that time, so
  the view flickers once, and the cycle starts again. The log's second line
  counts these as "gray restarts".
- **Code:** text 23,904 B to 24,812 B with this container's clang 18
  (+908 B); data 36 B.
- **Tests:** the renderer's reference hashes are of the two planes now, and
  `test_vox_world -o DIR` writes PGM pictures; game_sim takes an LCD
  lseek, lcdmode and a SysTick that moves on as it is read, so sim_vox and
  test_vox_client.py run the gray loop.

## Step 2 as built (same branch, 2026-12-14)

- **Five textures, 8x8 at 2 bits a texel** (80 B, `texture` in
  vox_render.c): stone for dark blocks, grass on a light block's top with
  air above, grass side (a light fringe over dirt) on its sides, planks for
  other light blocks, water for liquids, moving two texels a second
  (`vr_frame`). 8x8 rather than 16x16: a ray is two pixels wide, so a block
  near by is only 10-20 rays across.
- **Levels:** a texel holds the level itself (0-3) as seen on a top or an x
  side; z sides are half a level darker (the checkerboard with the next
  level). Undersides stay flat.
- **Only within 7 blocks** (`TEX_FAR`); further faces are flat, and the
  flat shades were set to about the textures' average so there is no band
  where they meet. Edges are drawn over textures as before.
- **Code:** text 24,812 B to 25,080 B (+268) with clang 18 here; +1,176 B
  for steps 1 and 2 together.
- **Tests:** new reference hashes; the water differs between two values of
  `vr_frame`; stone near by has light specks and far off has none.

## Review fixes (2026-12-15)

- A black texel on a z side made tone 7, which wrapped: that pixel showed
  white and set a bit in the row below. Tones now stop at level 3; the test
  for near stone checks that it has no white.
- Faces 11 to 14 blocks away were drawn a level darker than nearer and
  farther ones (the fog's formula went negative before 14). Fog now starts
  at 14 only.
- The crosshair was an XOR of each phase, so over level 1 or 2 it only
  became the other middle level. It is now black over levels 0-1 and white
  over 2-3, the same in every phase.
- drivers/lcd.c: lcd_clear(), which runs when a program lets the LCD go,
  sets the SPI divider back too, so a gray program that crashes does not
  leave the kernel's console at 12.5 MHz. Needs the firmware reflashed;
  vox does not depend on it.

## Stack fix (2026-12-15)

On the board the first vox-gray build rebooted as soon as the view came up.
pump() ran from a hook inside vr_page, so the LCD write's system call sat
on cmd_vox (240 B) + vr_page (280) + pump (56) + game_write_page (16), and
the kernel's write path (about 280 B with the SVC frame) plus a saved
context went past vox's 1 KB stack less the kernel's 128 B red zone: the
scheduler panics with "stack overflow vox". The renderer is now
vr_start() + vr_column(x), its per-page values in a static (120 B of bss),
and play() calls pump() between columns, at cmd_vox's depth. The renderer's
own peak no longer includes a system call.

## Gray menus (2026-12-15)

The text pages use the gray too. Nothing keeps them as a picture: pump()
draws each text page again for every phase (ui_page in bin/vox.c), with
that phase's level 1 and 2 dots in `tone`, and shade() puts a level under
the drawn pixels, around them (the drawn turned white), or over them. That
costs about 30 B of bss; vox's text grew by about 0.7 KB.

- Title screen (connecting, joining, loading): a light gray sky with the
  name, the status on white, grass and dirt along the bottom. It shows from
  the start: vox sets the 95 Hz scan and the faster SPI right after it
  opens the LCD, and sets them back before it closes it.
- Top line: what is in hand and how many on dark gray, white bars for
  health and food (light gray for what is missing), frames a second, C in
  creative, and a black line under it.
- Belt and pack: light gray tiles, the chosen one black with its item in
  white; empty armour slots show their outline in gray. The pack's two
  info lines are white on dark gray.
- Chat: a dark gray header, the input line on light gray. New chat lines
  over the view sit on a light gray band.
- Death screen: all light gray.

Menus wait with pump_for(), which sleeps until about 1 ms before each
phase. The page 0 write goes out NNGRAY4_LEAD_US before its phase, as in
nngray4_show(). Deepest stack: cmd_vox 232 + pump 40 + ui_page 72 + panel
96 + cell 48 + nn_snprintf's chain about 200, about 690 B; the LCD write
from pump, about 630 B.

The host simulator's SysTick follows the real clock while a connection is
open, so pump()'s short busy waits no longer move simulated time ahead of
the test server.

## Furnace and chest (2026-12-15)

vox now opens furnace and chest windows as well as the crafting table.

- 0x2d picks the kind from the window type: crafting table, furnace, or any
  other window with 1..54 slots, which is shown as a chest (hoppers,
  dispensers and the like show as rows of 9 too).
- A chest's items live in a union with the view buffer (`big.box[54]` over
  `big.view`), so a 54-slot chest costs no extra RAM; the view pages are
  marked dirty when a chest opens. Pack slots stay in ui.slot.
- Furnace: input (slot 46), fuel (47), result (48). 0x31 properties 0..3
  fill ui.prop: the fire bar is prop0/prop1 over 13 px, the cook arrow
  prop2/prop3 (200 if unset) over 28 px.
- Chest page: rows of 9 cells; a big chest scrolls so the cursor row stays
  on screen, with a gray line between the chest and the pack rows.
- Clicks send the window's own slot numbers; a furnace click on 46..48
  sends 0..2, a chest slot sends its index, pack slots follow the window's
  slots. vox_proto accepts up to 90 window items.
- Esc/E closes only with an empty hand, as before ("Empty hand first").

Sizes here (clang 18): vox text 25840 -> 27104, data 36, bss 5332. The
user's toolchain makes vox about 10% smaller, so about 24.5 KB against the
25600 B XIP slot; `make compact` on the user's machine is the real check.
Deepest stack is still about 700 B.

## Frame and LCD work (2026-12-23)

Each 3D frame scans the packed window down to its highest occupied layer.
This bound shortens upward rays and skips sky rows when the eye is above
all blocks. A new scan also handles removed blocks and reloaded columns.
Aiming still uses the full window and exact reciprocal values.

The shared view and chest workspace grows from 768 to 920 bytes during
play. It now also holds unshaded belt pixels (128 bytes), the hand label
(16) and FPS text (8). Inventory changes and slot selection invalidate
the belt and hand together. Each LCD phase still applies its own shading.
Terrain reloads prioritize the player's column and service the LCD between
columns. Physics resumes after the requested columns have been processed.
