# LCD grayscale experiments

Three programs were built, installed and tried on the NUC140: `graydemo`
compares the original three-phase methods, `graycal` calibrates the shades,
and `lcdpwm` switches all pixels at once. A share of time cannot be read
directly as an evenly spaced optical brightness, so this round records both
software measurements and what the user saw.

`lcdphase` and nanoDLA measurements followed: at 40 Hz one all-pixels command
takes about 4.7 µs and a whole frame about 4.6 ms, and the captures show no
missing 9-bit transfers. The new program compares the APO, INV and RAM
methods with the S0 and S1 scan settings. These measure the input signals;
the panel's scan phase and stable grayscale are not yet confirmed. See
[LCD timing measurements and use](LCD_TIMING_2026-10-20.md).

On 2026-10-21 the user found RAM/S1/40 Hz at 44% and 56% the most
acceptable, but with a slow diagonal refresh. All four RAM write orders still
showed moving patterns; `graycal`'s 75 Hz, 7/16 and 9/16 MIX calibration
screen is back in use. See [the write-order experiment and its results](LCD_ORDER_2026-10-21.md).

On 2026-12-14 `graysync` was added to test restarting the controller's scan
with a command, the approach the Arduboy uses for steady gray, so each
picture can be written ahead of the scan; see
[locking gray phases to the LCD's scan](GRAYSYNC.md).

The most acceptable so far is **MIX at 45 or 75 Hz**. The uneven shades of a
fixed 1/3 and 2/3 led to the **44% / 56%** calibration; MIX still shows small
moving dots. Switching the whole panel quickly drifts darker and lighter by
itself at 40 Hz while scrolling down, and flickers clearly at 45 Hz and
several higher rates. **That method has not produced a stable gray and is
not used as the games' default.**

## The panel and its limits

The driver is 128x64 at 1 bit a pixel; SPI3 uses 9-bit transfers, the top bit
telling commands from data. The vendor BSP's initialization sequence
`EB 81 A0 C0 AF` matches the UltraChip UC1601's bias, contrast, mapping and
display-enable commands. **The UC1601 is therefore a controller inferred from
the protocol; the panel's IC is not confirmed.**

The [UltraChip UC1601 data sheet](https://www.orientdisplay.com/wp-content/uploads/2022/08/uc1601.v1.0d1.pdf)
gives internal frame rates of 76 and 95 Hz (in that revision) and maps the
display RAM one bit per pixel. That can only explain possible limits; it does
not mean this panel's scan rate was measured at 76 Hz. The
[Nuvoton board manual](https://www.nuvoton.com.cn/export/resource-files/UM_Nu-LB-NUC140_EN_Rev2.0.pdf)
gives the wiring but not the panel's IC.

SPI writes, the LCD's internal scan and the liquid crystal's response are
different speeds. Even at 180 writes a second the picture can flicker, band
or ghost from the scan's sampling, lack of synchronization, the crystal's
response and temperature. Ghosting from about 20 fps does not mean SPI can
only carry 20 fps; a slow response may help average the shades, but does not
guarantee a usable gray.

The first three programs keep the original bias, contrast and frame rate.
The first two change only the pixel data; `lcdpwm` also uses the all-pixels-on
command, without cutting the LCD's power. The later `lcdphase` also compares
two scan settings, with bias and contrast unchanged.

## Building, installing and running

```sh
make sdk
python3 tools/nncp.py --host 192.168.2.214 put sdk/build/graydemo.nxe /bin/graydemo
```

On the board's shell:

```sh
graydemo                    # 45 frame writes a second by default
graydemo -t 10 -r 150        # 10 seconds, a three-phase cycle of about 50 Hz
graydemo -t 3 -r 0           # unlimited, to measure throughput
graydemo -t 10 -r 120 -M     # plus an inverted rectangle moving about 20 times a second
launch graydemo -r 120       # frees the calling shell and keeps showing
```

The numbers at the top are the target frame write rate and the target
three-phase cycle rate. The real rates are what the program prints when it
ends or changes mode; a setting beyond what it can do does not reach its
target.

The screen, top to bottom:

| Row | Method | Purpose |
| --- | --- | --- |
| SYNC | all pixels of a shade switch together | shows whole-area flicker most easily |
| MIX | neighbouring pixels in different phases | about the same number of dark pixels in each phase of an area: is it steadier? |
| DOT | fixed 1/3 and 2/3 dot patterns | spatial dithering for comparison, with no averaging over time |

Each row is 0, 1, 2, 3 from left to right. First see whether the middle two
can be told apart, then compare flicker, moving patterns and motion trails.

| Control | Effect |
| --- | --- |
| Left / Right | lower / raise the switching rate |
| 1-9 on the keyboard or the board's keypad | 30, 45, 60, 75, 90, 120, 150, 180, 240 Hz |
| Space | start / stop the six-pixel-wide inverted rectangle |
| Enter, Escape | leave normally |
| SW_INT | stop the program, also under `launch` |
| Ctrl-C over telnet | stop it in the foreground |

After `launch` the output goes to the UART and logins reopen when the program
exits; `/etc/rc` and the boot defaults are not changed.

## Board measurements, 2026-10-20

NUC140 at about 50.19 MHz, the existing firmware, DHCP `192.168.2.214`. Each
rate ran for at least 3 seconds with no LCD shell; one telnet shell stayed
during the measurements.

| Target frame writes Hz | Measured writes Hz | Measured gray cycle Hz | Write calls' share of the time | Late frames |
| ---: | ---: | ---: | ---: | ---: |
| 30 | 30.0 | 10.0 | 12.0% | 0 |
| 45 | 45.0 | 15.0 | 18.0% | 0 |
| 60 | 60.0 | 20.0 | 24.0% | 0 |
| 75 | 75.0 | 25.0 | 30.0% | 0 |
| 90 | 90.0 | 30.0 | 36.3% | 0 |
| 120 | 120.0 | 40.0 | 48.0% | 0 |
| 150 | 150.0 | 50.0 | 60.0% | 0 |
| 180 | 180.0 | 60.0 | 72.0% | 0 |
| 240 | 209.1 | 69.7 | 95.5% | 387 |
| unlimited | 210.6 | 70.2 | 97.6% | n/a |

These are **software transfer and scheduling figures, not optical
measurements**. A whole 1024-byte write usually takes about 4 ms; interrupts
during the scan push single writes up to 5 ms. The share includes time
preempted during writes, so it is not an exact CPU load. The user preferred
45 and 75 Hz in practice, so a high write rate alone does not decide the
picture quality. 240 Hz is overloaded and not suitable as a game default.

The schedule's millisecond rounding error was fixed: a single accumulator at
120 Hz repeated 8/8/9 ms, giving one phase more time. Now each of the three
phases has its own identical remainder accumulator, spreading the time evenly
over a full cycle. After the fix a 3-second test at 120 Hz gave each phase
1000 ms, and 30-180 Hz are equally close to balanced. Overload and other tasks
can still upset the proportions, so the output lists each phase's total dwell
time and the late count. Dwell time is estimated from the write start times,
not read back from the LCD.

## SDK and memory

`sdk/include/nngray.h` provides the header-only `nngray_put()` and
`nngray_dwell()` for other NXE programs; no kernel RAM was added.

```c
#include "nnnix.h"
#include "nngray.h"

/* A partial sketch without error handling; graydemo.c has the full cleanup and input. */
uint8_t *frames = malloc(NNGRAY_BYTES);  /* 3072 bytes: three paged monochrome frames */
memset(frames, 0, NNGRAY_BYTES);
nngray_put(frames, 20, 20, 1, NNGRAY_MIX);  /* one light gray pixel */
/* Write frames + phase * NNGRAY_FRAME for each phase in turn, with equal dwell times. */
```

This version computes the three phases in advance and only sends data on an
update, which suits testing the panel. It uses 2048 bytes more than a
monochrome 1024-byte buffer, and the demo has a 2048-byte stack. Moving
objects redraw only the columns they touch, and the scene changes at
three-phase cycle boundaries.

A game could instead keep two bitplanes (2048 bytes) and a small output
buffer, producing the phases page by page and trading RAM for CPU; this was
not implemented here. Even when a game updates at only 15-20 fps, temporal
grayscale still needs the phase frames sent at a high rate all the time, not
only when the scene changes. A real game should keep files, network and
drawing within a measured frame budget so long work does not hold up the gray
refresh.

The host tests cover every pixel, page boundaries, the share of dark pixels
per phase, static dot coverage, out-of-range protection and the dwell balance
from 1 to 240 Hz. Judging the real shades, banding and trails still needs eyes
or optical measuring equipment.

## Calibrating the shades: graycal

At three-phase 45/15 Hz and 75/25 Hz the user saw that 1 was too light and 2
too close to 3: equal shares of time do not give equal visual steps.

`graycal` uses a 16-slot pulse density pattern instead, with the two middle
shades adjustable separately; the pulses are spread out so the dark slots do
not join into long pulses. The defaults are 7/16 and 9/16, shown rounded as
44% and 56%. MIX spreads the pixels' phases, which reduces patterns moving in
one direction; the user reported random moving dots on close inspection but
found it acceptable at a normal look. This is still a grainy simulated gray,
not calibrated with a photometer.

```sh
python3 tools/nncp.py --host 192.168.2.214 put sdk/build/graycal.nxe /bin/graycal
```

On the board:

```sh
graycal                           # 75 Hz, 7/16 and 9/16
graycal -r 45 -l 7 -d 9
launch graycal -r 75 -l 7 -d 9    # the MIX calibration screen found most acceptable
```

Q/A make shade 1 darker/lighter and W/S shade 2, 1/16 at a time; Left/Right
change the rate; Enter, Escape or SW_INT end it. `-l` and `-d` each take
0-16; the ends 0 and 3 stay white and black. A full 16-slot sequence repeats
at 1/16 of the frame write rate; the pixels' pulses are interleaved, so this
is not the same as the original three-phase "phase Hz / 3".

The demo uses a fixed 1024-byte text background, a 1024-byte output frame
and a 512-byte phase mask table, **2560 bytes** in all, plus a 2048-byte
stack. The gray bars are composed byte by byte, with no 16 stored frames. It
kept up with its schedule at both 45 and 75 Hz. `nngray_pdm16()` and
`nngray_tile16()` are in the SDK's `nngray.h` for other programs.

## Switching all pixels: lcdpwm

A separate comparison suggested by the user: write a white background with
black text, then switch between the controller's `A5` (all pixels on) and
`A4` (show the RAM again). Each switch is a single 9-bit command, with no
1024-byte resend. Text pixels stay on and the background alternates as a
whole. This can only change the average shade of the whole background; it
cannot give each pixel its own gray.

`sys_lcdmode()` may only be called by the task holding `/dev/lcd`; others get
`SYS_ENODEV`, and an invalid mode `SYS_EINVAL`. The command is protected by
the LCD mutex; an SPI timeout returns `SYS_EIO`. `NN_LCD_INVERT` and
`NN_LCD_FAST` were added later, with a 4 B static mode cache; on close or
cancellation `lcd_clear()` first sends `A4/A6/A0` to restore the normal
state. Details are in the timing document above.

This needs this round's firmware update: **106644 bytes, CRC32 `7bb6541d`**
was installed, replacing 106476 bytes, `526aefad`. The `dhcp` line in
`/etc/rc` was kept and the board still gets `192.168.2.214` after a restart;
the temporary console font setting was restored to small.

```sh
python3 tools/nncp.py --host 192.168.2.214 put sdk/build/lcdpwm.nxe /bin/lcdpwm
```

On the board (a time limit is advisable for comparisons):

```sh
lcdpwm -t 5 -r 40 -d 50
lcdpwm -t 5 -r 250 -d 44
```

1/2/3/4 choose 0%, 44%, 56% and 100% on; Left/Right change the rate and
Up/Down the duty by 5%; Enter, Escape or SW_INT end it. The program does not
start at boot.

Microsecond timing uses the existing SysTick, keeping the original clock
settings; short pulses busy-wait. **This is an experiment, not yet a
CPU-saving timer-driven version.** Input is handled during the off time,
against the scheduled start of the next cycle, so the loop's overhead does
not lengthen the off time and distort the duty.

| Target full ON/OFF cycle Hz | Measured in software (about 3 s, 50%) |
| ---: | ---: |
| 75 | 75.1 |
| 250 | 250.1 |
| 500 | 500.1 |
| 1000 | 1000.3 |

These are command scheduling rates, **not an optical gray rate the panel can
show**. The user reported clear flicker at every rate; 40 Hz looked better at
first, but with fixed settings it drifted darker and lighter by itself, and
after a key press a refresh moving downwards was visible; 45 Hz flickered
badly too. So this screen was dropped in favour of `graycal`. The effect may
come from the internal scan's sampling or beating, but without a sync signal
or optical equipment this round could not confirm the cause, nor claim a
stable gray from switching the whole panel quickly.

## Verification and next steps

The host tests cover pixel duty, the 16-slot masks, the per-pixel shares of
the real calibration screen, text and page boundary protection, command
contents, SPI timeouts, access control and the existing project tests. The
board tests cover timed exit, keyboard adjustment, Ctrl-C, SW_INT,
close/reopen, other tasks being refused control of the LCD, memory recovery,
the font demo and the network still working.

The final `make host-test` ran 45 groups with 240442 assertions and no
failures, plus the shell and Python tests; 39 board checks passed. After each
run a telnet shell's free heap returned to 7352 bytes; the calibration
program's stack peaked at 728/2048 bytes, SPI timeouts and UART errors/drops
were 0, and no new crash record appeared. The data is in
[the verification summary](gray-2026-10-20/summary.json) and the JSON files
and logs beside it.

The diagnostic task that injects keys needs extra RAM itself: injecting while
a telnet shell stayed was once refused for lack of memory. Freeing the shell
with `launch` and running the same injection test passed; a real keyboard
needs no such diagnostic buffer. This is a resource limit of this round's
test tools, and it also shows that large games need to leave memory for the
background services.

Improving the picture further needs measurements of the panel's scan and
optical response rather than ever higher command rates. Games can use
adjustable MIX or static spatial dithering for now, accepting some grain or
flicker depending on the content. The experimental schedule was not added as
a resident kernel refresh task, and the bootloader was not changed.

### To be verified: is a new state replaced before it is scanned?

The user suggested that sending the next picture before the crystal has
responded may keep intermediate states from being shown. That has two layers.
The controller's scan is independent of the host's RAM writes, so old data
may be overwritten before the rows concerned are read, and a whole host frame
is not guaranteed to be scanned out complete; a slow optical response of the
crystal is not the same as the controller dropping commands. The UC1601 data
sheet describes independent RAM access and row-by-row scanning on page 25 and
the internal clock on page 19, but the real IC and its actual rate are still
unconfirmed.

`lcdpwm` uses the `A4/A5` flag and does not resend frames, so frame RAM being
overwritten does not explain that result on its own. The data sheet says all
pixels on affects the active column drivers; whether the flag takes effect
immediately, row by row or latched per frame on the real panel was not
confirmed from it. Its relation to the scan and polarity timing may still
mean that 50% of the host's time does not give every pixel the same effective
drive. Scrolling downwards and rate-dependent shade changes fit a lack of
synchronization, but do not establish the root cause.

So "not used for now" only means this round's unsynchronized whole-panel
switching did not reach a stable picture; it does not prove that whole-panel
temporal grayscale is impossible in principle. The next discriminating
experiment should first establish the scan timing and when the flag takes
effect, then compare synchronized switching. Waiting for SPI busy to end
confirms only that the transfer finished, not that the pixels are shown.
