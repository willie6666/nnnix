# LCD grayscale

The onboard LCD shows one bit per pixel. nnnix gets four shades by showing
three one-bit pictures in turn, fast enough that the eye averages them.
The launcher, Slide's menus, the file picker, the text editor, Video
Player (including NNV2 videos), the keypad text editor, Vox and the SDK's
`nngray4.h` all use the same method.

## The panel

The display is 128 × 64 pixels on SPI3 with 9-bit transfers (the top bit
tells commands from data). The vendor initialization sequence
`EB 81 A0 C0 AF` matches the UltraChip UC1601's commands, so the
controller is inferred to be a UC1601 or close to it; the panel's IC is
not confirmed. The [UC1601 data sheet](https://www.orientdisplay.com/wp-content/uploads/2022/08/uc1601.v1.0d1.pdf)
gives internal frame rates of 76 and 95 Hz and has no gray mode and no
sync output. Writing a whole frame takes about 4.6 ms at the kernel's
SPI speed, and the liquid crystal smears above about 20 frames a second.

## The method

The settings were picked by eye on the board with `graysync`:

- the controller scans at 95 Hz (`sys_lcdmode(NN_LCD_FAST)`);
- a new picture goes out every 10,549 µs (94.80 Hz on that panel), one
  per scan;
- a three-phase cycle: level 0 is white, level 1 is dark in one phase of
  three, level 2 in two, level 3 always;
- each pixel's phases start at an offset from an 8 × 8 Bayer cell, so
  every phase carries about a third of each shade (switching all pixels
  of a shade together flickers far more);
- SPI3 runs at 12.5 MHz (divider 1) while gray is shown, so each write is
  short. Page 0 goes out 600 µs before its phase; a phase more than
  500 µs late restarts the schedule.

No controller command restarts the panel's scan (display off/on,
multiplex rate and frame-rate changes were tried), so the writes cannot be
locked to it. About every 20 seconds, at uneven times, a few lines sweep
down with wrong shades for a moment while the panel's own clock drifts
past the write schedule. Retune the period if another panel's clock
differs.

## Where it runs

- **Kernel** (`kernel/console.c`): a short-lived task draws the launcher
  in gray. It stops when a program, the console or `/dev/lcd` takes the
  screen, and falls back to one bit when the heap is short.
- **Programs**: `sdk/include/nngray4.h` is a header-only loop for any NXE;
  the system's list screens share `bin/list_ui.h`, built on it.
- **Timer scan** (`sys_lcdscan()`, Standard only): TIMER1 writes the
  latest complete pair of planes for up to six pages at each phase, so a
  program can block on flash or the network without the shades breaking
  up. Vox uses it; see [the Vox design](VOX.md#four-shades-on-the-lcd).
  Diagnostic leaves it out and the call answers `ENOSYS`.

## Using it in a program

Pixels go in two bitplanes of 1,024 bytes each (`nngray.h`): plane 0
holds bit 0 of each level, plane 1 bit 1, in the LCD's page layout
(128 bytes a page, bit 0 the top row). `nngray_put(planes, x, y, level)`
sets one pixel.

```c
#include "nnnix.h"
#include "nngray4.h"

int lcd = sys_open("/dev/lcd", O_WRONLY);
uint8_t *planes = malloc(NNGRAY_BYTES);      /* 2048 bytes */
struct nngray4 g;
nngray4_start(&g, lcd);                      /* 95 Hz scan, fast SPI */
for (;;) {
    int shown = nngray4_show(&g, planes);    /* waits for its phase, writes it */
    if (shown < 0) break;
    if (shown == NNGRAY4_PHASES - 1) draw(planes);   /* between cycles */
}
nngray4_stop(&g);                            /* 76 Hz, the kernel's SPI speed */
```

`nngray4_show()` builds and writes one page at a time from a 128-byte
buffer inside the struct, so no second frame is needed. Work between two
calls must fit in one phase less the write, a few milliseconds; drawing
only after the last phase keeps each cycle one consistent picture.
Temporal gray needs the phases sent continuously, not only when the scene
changes. Closing `/dev/lcd` restores the normal mode and SPI speed, also
when the program is killed.

## Test programs

These SDK examples (`make sdk`, then copy `sdk/build/NAME.nxe` to
`/bin/NAME`) were used to find the method. All hold `/dev/lcd` and end
with Enter, Esc, SW_INT or Ctrl-C.

| Program | What it does |
| --- | --- |
| `grayshow [-s N] [-t SECS] [-p US]` | Four demo screens drawn with `nngray4.h`: shades and a ramp, blocks, scrolling hills, an inventory. `make host-test` writes them as `build/host/grayshow-1.pgm` to `-4.pgm` |
| `graysync [-m off\|den\|mux\|frm] [-f\|-l] [-b] [-p US\|-r HZ] [-c 3\|5] [-n 0..8] [-v 7\|3\|1] [-t SECS]` | Tests whether a controller command restarts the scan; its defaults are the picked settings. The top half switches all pixels of a shade together, the bottom half uses the Bayer offsets |
| `grayfreq` | Temporal-only four shades where a shade always has the same phase: `-r HZ` or `-p US`, `-d` light percent, `-s 0\|1` scan setting, `-a` sweep, `-w` full writes, `-t SECS` |
| `lcdphase` | Compares the all-pixels-on command, inversion and full-frame writes (`-m apo\|inv\|ram`) at two scan settings (`-f`), with `-p`/`-r`, `-d` and write orders (`-o std\|rev\|ltr\|rtl`, `-b`) |
| `lcdpwm [-t SECONDS] [-r PWM_HZ] [-d BLACK_PERCENT]` | Switches the whole panel between all-on and RAM contents with one command per switch. It flickers at every rate and is not used for gray |

`sys_lcdmode()` may be called only by the task holding `/dev/lcd`
(others get `ENODEV`). Its flags are `NN_LCD_ALL_ON`, `NN_LCD_INVERT` and
`NN_LCD_FAST`; `NN_LCD_NORMAL` restores the defaults.
