# Locking gray phases to the LCD's scan: graysync

Every gray test so far (`graydemo`, `graycal`, `grayfreq`, `lcdpwm`,
`lcdphase`) wrote pictures on a free-running timer. The controller scans its
RAM on its own clock, so the place where one picture gives way to the next
drifts across the panel; that fits the moving dots, rolling bands and slow
diagonal refresh seen on the board. `graysync` tests the one idea not tried
yet: **force the controller's scan to restart at a known moment, then write
each picture just ahead of it.**

## Where the idea comes from

- **Arduboy (SSD1306, no VSYNC pin).** The ArduboyG library gets steady
  3- and 4-shade gray at about 135-150 planes a second by "parking" the
  controller: it shrinks the multiplex ratio (`A8`) so the row counter sits
  on one row, writes the next plane, then restores the ratio, so every scan
  starts when the MCU says. See the
  [ArduboyG thread](https://community.arduboy.com/t/arduboyg-grayscale-library/10617)
  and the author's
  [park-row prototype](https://gist.github.com/tiberiusbrown/6da1a02d06f263efb796103154e6b0f6).
- **Grayscale on 1-bit FSTN panels.** A
  [project driving the panel's own sync lines](https://hackaday.io/project/185071-grayscale-on-1-bit-lcds/details)
  found that with frames locked to the host, a 3-frame cycle gives 4 levels
  at about 40 Hz, and that giving neighbouring pixels different phases is
  what removes visible flicker.
- **TI-83/84 calculators** never had a sync either; their gray relied on
  checkered phase patterns and tuning the timer by hand
  ([forum discussion](https://omnimaga.org/asm-language/flickerless-grayscale)).
  That is what `graycal` MIX already does.
- **Game Boy.** Its LCD and controller take 2 bits a pixel and do the
  frame-rate control in hardware, in step with their own scan. It shows how
  far careful 4-shade art can go, but there is no technique in it to copy
  for a 1-bit controller.

The [UC1601 data sheet](https://www.orientdisplay.com/wp-content/uploads/2022/08/uc1601.v1.0d1.pdf)
has no gray mode, no partial display, no COM-end and no sync output. It
does have three commands that might restart the scan:

| Method | Commands | Why it might restart the scan |
| --- | --- | --- |
| DEN | `AE AF` | display off (sleep) and on: the oscillator and scan may start again |
| MUX | `22 23` | multiplex rate 49, back to 65: the nearest thing to ArduboyG's `A8` |
| FRM | `A1 A0` | frame rate 95 Hz, back to 76 Hz: the scan clock divider is reloaded |
| OFF | none | the same schedule with no command, for comparison |

None of these is documented to reset the scan; that is what the board has
to show.

## What the program does

One phase is one picture, held for about one scan (`-p`, default 13158 µs =
76 Hz, the data sheet's nominal rate). A gray cycle is 3 phases (levels dark
0/1/2/3 of them) or 5 (0/2/3/5, near `graycal`'s 44%/56%). Each phase:

1. Page 0 of the next picture is written 600 µs early, when a top-down scan
   should be at the bottom.
2. When S (or the board's keypad 5) was pressed, or on the first phase of
   every N-th cycle when `-n` is above 0, the method's two commands go out,
   with interrupts off for a few microseconds so the program can never stop
   between "off" and "on". The default `-n 0` sends them only on S.
3. Pages 1-7 follow; they take about 0.6 ms a page, faster than the scan's
   ~1.6 ms, so they stay ahead of it.

With a 3-phase cycle and an even N the command comes every 6, 12 or 24
scans, an even number: if it resets an alternating drive polarity, both
polarities still get equal time.

The top text pages are the same in every phase. Rows 16-39 (**SAME**) switch
every pixel of a shade together, which shows tearing most clearly; rows
40-63 (**MIX**) give each pixel a phase from an 8x8 Bayer cell, as `graycal`
did. Shades 0-3 run left to right.

The commands are written straight to SPI3 while the program holds
`/dev/lcd`, so no firmware update is needed. Each pair ends in the state it
started from (display on, multiplex 65, 76 Hz); closing still restores
`A4/A6/A0`. It uses 1280 bytes of heap and a 2048-byte stack.

## Building and installing

```sh
make sdk
python3 tools/nncp.py --host 192.168.2.214 put sdk/build/graysync.nxe /bin/graysync
```

## Trying it on the board

```sh
graysync                       # the picked settings: FRM, 95 Hz, 10549 µs, -v 1
graysync -l -m off -v 7        # the first version: OFF, 76 Hz, the kernel's SPI speed
graysync -m mux                # M picks a method, S sends it once
graysync -m frm -n 8           # and every 8 cycles (24 scans) as well
graysync -c 5                  # five-phase cycle, 40%/60% middle shades
graysync -f                    # controller at 95 Hz, 10549 µs phases (94.80 Hz)
graysync -f -b                 # and level 1 at 1/2 instead of 1/3
graysync -f -v 3               # SPI at 6.3 MHz instead of 3.1 (-v 1: 12.5 MHz)
```

| Key | Effect |
| --- | --- |
| M, or USB keyboard 1-4, or the board's keypad 1-4 | pick OFF, DEN, MUX, FRM (sends nothing) |
| S, or the board's keypad 5 | send the picked method's commands once |
| Left / Right | phase 200 µs longer / shorter |
| A / D | phase 50 µs longer / shorter |
| Q / E | phase 1 µs longer / shorter |
| C | 3- or 5-phase cycle |
| F | controller at 76 or 95 Hz; resets the phase to 13158 or 10549 µs |
| B | level 1 at 1/3, or boosted to 1/2 (a checkerboard of 1/3 and 2/3) |
| V | SPI clock divider 7, 3, 1: 3.1, 6.3, 12.5 MHz (7 again at exit) |
| N | repeat every 0 (only on S), 1, 2, 4, 8 cycles |
| Enter / Escape / SW_INT / Ctrl-C | end |

The summary printed on exit or on every change gives phases per second,
commands sent, SPI errors, late phases and the slowest page write.

### What to look for

1. **OFF first.** Watch the SAME rows. A band rolling up or down is the
   phase period beating against the scan. Change the period with
   Left/Right, then A/D, until the band moves as slowly as you can get it:
   that period is this panel's real scan period. Note it.
2. **Then each method at that period.** If a method restarts the scan, the
   band **stops in place**, and stays still when you move the period a
   little either way (a few A/D presses), where OFF would start rolling
   again. That is the result that matters.
3. If one method holds still, compare the MIX rows with `graycal`: the
   moving dots should be gone; what remains should be a fixed fine texture.
   Then try `-c 5` and `N`.
4. If a method makes the whole panel flash, go dim or show a dark line at
   each command, note it: that tells us the command does something, but not
   the right thing.

Run tests for a minute or so at a time. If a faint copy of the test picture
stays on the panel after the program ends, stop and leave the board running
the normal console for a while; an LCD driven with an unbalanced polarity
can hold an image.

## On the board, 2026-12-14

The first version repeated the command every 6 scans as soon as M picked a
method. The user reported that OFF (no command, 13158 µs a phase) already
looked good, with the shades now and then shifting slightly; after pressing
M the picture could vanish and a single line ran from top to bottom over and
over. One press of M picks DEN, so the likeliest reading is that `AE` puts
the controller to sleep and lets the LCD voltage fall, and the panel never
recovered before the next `AE AF`. Which method was showing was not
confirmed. The line suggests that the command does disturb the scan, but
this is not proof of a usable restart.

So M now only picks a method and S sends it once. The slight shade shift in
OFF fits the phase period running a little off the panel's own scan: each
time the boundary between two pictures crosses the screen, one band shows a
phase twice or skips one. With A/D and then Q/E it should be possible to
make that rare; a period 1 µs from the panel's gives one crossing every
few minutes, though temperature moves the panel's clock.

Next on the board: tune OFF until the shift is rare and note the period;
then pick MUX or FRM and press S at moments when a shifted band is visible,
and see whether the band jumps away or disappears. DEN only once, if at
all.

### Second look, same day

With the 3-phase cycle the MIX rows (bottom half) flickered much less than
the SAME rows, so vox should use the MIX pattern. The 5-phase cycle
flickered a lot: at 76 Hz it repeats only 15 times a second. Stills from
the user's video showed level 1 (1/3) almost as light as level 0, level 2
clearly mid and level 3 dark, so the steps are uneven.

Two options were added for that:

- **F (or `-f`)** sends the controller's 95 Hz frame rate (`A1`) through
  `sys_lcdmode(NN_LCD_FAST)` and sets the phase to 10526 µs, one picture per
  scan. A 3-phase cycle then repeats 31.7 times a second instead of 25.3.
  The period still needs tuning with A/D and Q/E, since the panel's clock
  is not exact. With F on, FRM sends `A0 A1`, so it ends at 95 Hz.
- **B (or `-b`)** darkens level 1 on every other pixel, in a checkerboard,
  for an average of 1/2 with c=3. In the MIX rows each checkerboard class
  is spread over the phases by itself, so every phase still holds about
  half the area dark (33/31/32 of 64 pixels). Spreading by the plain Bayer
  value would give 33/21/42 and flicker.

### Third look: 94.80 Hz

The user's results with F: at 76 Hz a flash about every 0.5 s, at the
95 Hz default about every 3 s, and around 94.80 Hz (10549 µs, now the
default for F) only about every 20 s, at irregular intervals. Between
flashes the four shades look right. Each flash is several lines sweeping
down and changing shade for about 1.5 s. B was not needed.

Pressing S with MUX or FRM during a sweep did nothing, so neither command
restarts the scan; there is no way found yet to lock to it.

A sweep is the panel's scan passing through the part of the frame being
written, so some rows show one phase twice or skip one. Tuning the period
makes this rarer but longer, by the same factor; the irregular spacing fits
the panel's own oscillator wandering a little (temperature, supply), since
near the match a tiny change moves the interval a lot. What can shorten a
sweep is a shorter write: V / `-v` raise the SPI clock. If the panel takes
6.3 or 12.5 MHz cleanly, each sweep should pass in about a half or a
quarter of the time. If the picture breaks up, the controller can't take
that speed.

## The pick, 2026-12-14

After trying V the user found **V1 with FRM** the best: SPI divider 1
(12.5 MHz), FRM picked, the 95 Hz scan, 10549 µs a phase, the 3-phase
cycle, MIX rows. These are now graysync's defaults (`-l` and `-v 7` give
the old ones). FRM only sends anything on S or with `-n`, and S showed no
effect, so the part that matters is the fast scan, the period and the fast
SPI. The sweeping lines still come about every 20 s.

## Using it elsewhere: nngray4.h and grayshow

`sdk/include/nngray4.h` packs the picked method for any NXE program:
`nngray4_start()` (95 Hz scan, SPI divider 1), `nngray4_show()` (waits for
the next phase and writes it, one page at a time from a 128-byte buffer)
and `nngray4_stop()` (76 Hz and the kernel's SPI speed again). Pixels go in
the two bitplanes of `nngray.h` (2048 bytes) with `nngray_put()`. The
header's comment has the loop to copy.

`grayshow` (sdk/examples/grayshow.c) is a first set of screens with it:

| Screen | What it shows |
| --- | --- |
| 1 SHADES | the four levels, a ball lit from one side, a 7-step ramp (odd steps a checkerboard of two levels) |
| 2 BLOCKS | Minecraft-style blocks: the top, left and right faces in three shades |
| 3 HILLS | a night scene in four layers that scroll at different speeds, redrawn every cycle |
| 4 MENU | an inventory window with item icons and hearts |

```sh
make sdk
python3 tools/nncp.py --host 192.168.2.214 put sdk/build/grayshow.nxe /bin/grayshow
grayshow            # Left/Right, Space or 1-4: screen; Enter/Esc: end
grayshow -s 3       # start on the hills
```

`make host-test` writes `build/host/grayshow-1.pgm` to `-4.pgm`: each
screen as the eye should average it, for a look before flashing.

## Not done yet

- MUX and FRM do not restart the scan (2026-12-14); DEN was not retried.
- If one does, the next step is the ArduboyG approach in full: tune the
  phase to just over one scan, choose shade steps by eye, and then decide
  whether vox can afford it. vox renders page by page from a 128-byte
  buffer, and temporal gray needs the phases re-sent all the time, not only
  when the scene changes.
