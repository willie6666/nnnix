/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_TEXTINPUT_H
#define NNNIX_TEXTINPUT_H
#include "textedit.h"
/* Run the common editor on the caller's open LCD/input. Use a scratch copy
 * if cancelling should preserve the original. -1 if there is no framebuffer. */
int textinput_edit(char *value, unsigned cap, unsigned mode, const char *title);
#endif
