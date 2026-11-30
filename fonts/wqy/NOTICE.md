# WenQuanYi Bitmap Song

Source: [upstream 1.0.0-RC1 BDF release](https://sourceforge.net/projects/wqy/files/wqy-bitmapfont/1.0.0-RC1/), `wqy-bitmapsong-bdf-1.0.0-RC1_GPLv2+.tar.gz`.

Archive SHA-256: `c29b2c2f5db73ff74d11a7dca9608414813da1c4240b7b6c829a58757b35ebe6`.

The converter uses `wenquanyi_9pt.bdf`, font version 0.9.9.8, medium weight, nominal 12-pixel strike. Copyright 2004–2010, WenQuanYi Project Board of Trustees, Qianqian Fang and the contributors listed in AUTHORS.

The font is licensed under GPL version 2 or later with the upstream font embedding exception. COPYING, README and AUTHORS here are unmodified copies from that archive. The same license and font embedding exception are retained for the generated NNF fonts. The conversion changes storage, cell placement and, when explicitly enabled, clips ink outside the selected cell; these generated files are not unmodified upstream releases.

`make fonts` preserves the original BDF, full source archive, license and conversion manifest in `build/fonts/`. These source files and the converter allow regeneration of both the full font and the demonstration subset. Include the font notices, license and corresponding sources when distributing generated font files.

The `nnfont` reader and tools themselves use the repository's GPL-3.0-or-later license, independently of the font data.
