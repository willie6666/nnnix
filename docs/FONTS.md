# File fonts and the SDK library

`sdk/include/nnfont.h` and `sdk/build/libnnfont.a` give other NXE programs a
font interface. It is an SDK static library: the linker keeps only the
functions a program uses, the code goes into XIP with the NXE, and the glyphs
are read from a file. The firmware's function table is unchanged and the
kernel holds no extra RAM for it.

## Building and using it

From the project's root:

```sh
make sdk
make fonts
```

`make fonts` downloads a pinned version of the WenQuanYi Bitmap Song BDF
sources, checks them with SHA-256 and produces:

| File | Purpose |
| --- | --- |
| `build/fonts/WQY12.NNF` | 30,503 characters, 701,593 bytes: the whole 9pt set in a 12x12 cell |
| `build/fonts/wqy12-demo.nnf` | 38 characters, 898 bytes: the demo screen's text and `?` |
| `build/fonts/manifest.json` | the sources, checksums, character count and list of clipped glyphs |
| `build/fonts/source/` | the original BDF, licence and author information |

WenQuanYi's **9pt is a nominal 12-pixel font**, not a 12pt (16 px) font scaled
down. The demo uses the original bitmaps with no smoothing or resampling. Some
glyphs in the BDF extend beyond the nominal cell: in the full set 288 glyphs
are clipped to the fixed 12x12 cell, listed in the manifest; none of the
demo's 38 glyphs is clipped. An application that needs those glyphs whole can
have `mknnf.py` use a larger cell and a suitable baseline and leave out
`--clip`, so the converter refuses ink outside the cell.

Upload the small font to try it (use the board's real address):

```sh
python3 tools/nncp.py --host 192.168.2.214 put sdk/build/fontdemo.nxe /bin/fontdemo
python3 tools/nncp.py --host 192.168.2.214 put build/fonts/wqy12-demo.nnf /home/wqy12.nnf
```

On the board's shell:

```sh
fontdemo /home/wqy12.nnf
fontdemo -t 3 /home/wqy12.nnf
fontdemo /home/wqy12.nnf "TEXT"
```

The last form shows TEXT (UTF-8) instead of the demo text. Without `-t` the
screen stays until Enter, Escape or SW_INT, or Ctrl-C when run from telnet.
`-t SECONDS` ends it automatically, and `-o /home/frame.raw` also saves the
1024-byte buffer sent to the LCD. Characters missing from the small font show
as `?`, and the number missing is reported.

The full font can live on the USB drive, leaving the internal flash for other
data:

```sh
python3 tools/nncp.py --host 192.168.2.214 --timeout 90 put build/fonts/WQY12.NNF /home/.wqy-upload
```

On the board, check with `df` that about 700 KiB is free for the temporary
copy, then:

```sh
cp /home/.wqy-upload /usb/WQY12.NNF
rm /home/.wqy-upload
fontdemo
launch fontdemo
```

`fontdemo` uses `/usb/WQY12.NNF` by default. `launch` frees the shell that
called it; logins reopen after the font screen ends. The program, the small
font and the full USB font were installed on the test board in this round.

## Using it from other programs

The SDK Makefile links `libnnfont.a` automatically, so programs in
`sdk/examples/` can just `#include "nnfont.h"`. With another build, link
`sdk/build/libnnfont.a` after the program's object files, and keep the SDK's
`-fropi -frwpi` and NXE linker script.

```c
#include "nnnix.h"
#include "nnfont.h"

int main(void)
{
    struct nnfont font;
    int e = nnfont_open(&font, "/usb/WQY12.NNF");
    if (e < 0) return 1;

    uint8_t bits[18];             /* 12*12 bits; larger fonts need a larger buffer */
    int advance = nnfont_glyph(&font, 0x4e2d, bits, sizeof bits); /* U+4E2D */
    if (advance >= 0) {
        int ink = nnfont_pixel(&font, bits, 5, 5);
        printf("advance=%d, pixel(5,5)=%d\n", advance, ink);
    }
    nnfont_close(&font);
    return advance < 0;
}
```

| API | Behaviour |
| --- | --- |
| `nnfont_open` / `nnfont_close` | open or close a font; errors are a negative `SYS_E*` |
| `nnfont_glyph` | look up a Unicode scalar, fill in its bitmap and return its advance; a missing glyph is `SYS_ENOENT` |
| `nnfont_pixel` | a glyph's pixel, 0 or 1; 0 outside the glyph |
| `nnfont_utf8` | strict UTF-8 decoding, including characters beyond the BMP; invalid input consumes one byte and returns an error |
| `nnfont_blit` | draw into a paged monochrome buffer, with clipping, dark or light ink and a transparent or opaque background |

After a successful lookup and before `nnfont_close`, this draws the glyph:

```c
uint8_t *frame = malloc(1024);
if (frame) {
    memset(frame, 0, 1024);
    struct nnfont_canvas canvas = { frame, 1024, 128, 64 };
    nnfont_blit(&font, bits, &canvas, 0, 0, 1, 0);
    /* Show it with nn_write_all(lcd, frame, 1024) after opening /dev/lcd. */
    free(frame);
}
```

`sdk/examples/fontdemo.c` shows the full cleanup and the keyboard and cancel
handling.

## Memory and speed

On ARM a `struct nnfont` is 16 bytes; the caller provides the glyph buffer,
18 bytes for 12x12. The library never calls malloc and never loads the whole
index or font into RAM, though opening the file takes a little memory in the
file system. Lookups use the file's sorted Unicode index, about O(log N) small
reads.

Each task should use its own handle and close the old one before opening
another file. Do not copy an open handle or let several tasks seek and read
through the same handle at once; different handles may refer to the same font
file. A game that draws the same text every frame should keep the rendered
text, or use a font holding only the characters its UI needs, rather than
looking them up in the file every frame.

`fontdemo` uses a 2048-byte stack and a 1024-byte heap frame; no font is built
into the program or the firmware. System calls share the program's stack, so
your own programs should leave stack room for file and device calls too.

## The NNF1 file format

All integers are little-endian. A 24-byte header:

| Offset | Content |
| --- | --- |
| 0..3 | `NNF1` |
| 4 | version 1 |
| 5, 6 | cell width and height, each 1..32 |
| 7 | flags, must be 0 |
| 8..11 | glyph count N |
| 12..15 | the suggested fallback character's Unicode scalar |
| 16..23 | reserved, must be 0 |

The header is followed by N sorted, distinct uint32 Unicode scalars, then N
fixed-size glyphs: a one-byte advance and `ceil(width*height/8)` bytes of
bitmap. The advance can be 0..255 and need not equal the cell width. Pixel
`(x,y)` is bit `y*width+x`, most significant bit first, with no padding
between rows. The file must be exactly `24 + N*(4 + 1 + bitmap_bytes)` long.

Opening checks the version, dimensions, reserved fields, the fallback
character and the file length, but does not scan the whole index (that would
read hundreds of KiB); the converter guarantees a sorted, unique index. The
format has no content checksum; check transfers with `sum` or SHA-256. A bad
font or a failed read reports an error; never use the buffer left by a failed
lookup as a glyph.

Converting another Unicode BDF:

```sh
python3 tools/mknnf.py FONT.bdf OUTPUT.nnf --width 12 --height 12 --baseline 10
python3 tools/mknnf.py FONT.bdf OUTPUT.nnf --text-file CHARS.txt   # a UTF-8 list of characters
```

BBX coordinates follow the [BDF specification](https://www.xfree86.org/current/bdf.html).
The font's source and licence are in [fonts/wqy/NOTICE.md](../fonts/wqy/NOTICE.md).

## Verification (2026-10-20)

- Host: 129 checks of font reading, UTF-8, clipping at the edges and across
  pages, with UBSan, plus 5 BDF conversion tests. The full host suite: 104714
  custom checks, 60 shell and 6 remote-server tests pass.
- Board: 27/27. The small font in flash and the full font on USB, the library
  linked into another independent NXE, lookups alternating between two USB
  handles, the fallback for missing characters, a bad file, Ctrl-C, Escape,
  SW_INT, repeated `-t` taking the last value, and the heap recovering
  afterwards all pass.
- The 1024-byte buffer rendered on the board matches a frame computed
  independently from the original BDF exactly: FNV-1a `5051a5c7`, SHA-256
  `f9f82dad87f9cc07006ad68857e3dd97b239d7a4e1a32da21455209c67474649`. The LCD
  write returned 1024; this verifies the frame sent to the LCD, not a photo of
  the panel or pixels read back.
- The library object is 1263 B of text and 0 B of data/bss. The demo's 2048 B
  stack peaked at 712 B; afterwards the heap was back to 7352 B free with a
  single telnet shell.
- The firmware stays at 106476 bytes, CRC-32 `526aefad`, with 24 KiB of XIP.
  The original `sysctl` settings and the `dhcp` line in `/etc/rc` were kept.

The test records are in [fonts-2026-10-20](fonts-2026-10-20/). This preview is
drawn from the frame buffer produced on the board, enlarged 4 times to show the
pixels:

![Preview of the LCD font screen](fonts-2026-10-20/lcd-preview.png)
