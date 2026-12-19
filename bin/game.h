/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_GAME_H
#define NNNIX_GAME_H
#include <stdint.h>

/* What the games in bin/ share (bin/game.c): the LCD as a 128x64 picture
 * drawn in RAM and shown whole, text in the firmware's fonts, the keys as
 * actions, a random number, and the time.
 *
 * Keys: arrows or WASD and the keypad's 2 4 6 8 are the directions; Space,
 * Enter and keypad 5 are the action key (GAME_A: not the letter A, which is
 * left); Esc, q and keypad 1 end the game (the board's SW_INT button always
 * does). A mouse button is the action key too. Volume: - and = (also on a
 * keyboard's keypad), keypad 3 louder and 9 quieter, the mouse wheel.
 * GAME_PAGE: Page Down. GAME_FASTER: keypad 7 and ]; GAME_SLOWER: [.
 * GAME_KNOB: F2 (a game may give it a keypad key with game_pad_map). */
#define GAME_W 128
#define GAME_H 64
enum { GAME_LEFT = 1, GAME_RIGHT = 2, GAME_UP = 4, GAME_DOWN = 8, GAME_A = 16, GAME_QUIT = 32,
       GAME_LOUDER = 64, GAME_QUIETER = 128, GAME_PAGE = 256, GAME_FASTER = 512, GAME_SLOWER = 1024,
       GAME_KNOB = 2048, GAME_BAG = 4096, GAME_NEXT = 8192, GAME_PREV = 16384 };

int  game_open(const char *name);    /* /dev/input and /dev/lcd: 0, or 1 (said why) */
void game_close(void);
#ifdef SIM_VOX_EXTERNAL
int  game_editor_frame(int on);    /* simulator shares a game instance with the child */
#endif
int  game_lcd_fd(void);             /* borrowed for a custom display renderer */

/* Input: game_poll reads what has come; pressed returns the actions pressed
 * since it was last called (and forgets them), held those held down now. */
void game_poll(void);
unsigned game_pressed(void);
unsigned game_held(void);
/* Optional observer (Slide): called after a raw event updates the input
 * state, with its mapped action and the current poll time for unfolding ms. */
struct nn_input_event;
void game_watch(void (*fn)(const struct nn_input_event *, unsigned, uint32_t));
/* The mouse's up-down motion since the last call (> 0: down). */
int game_mouse_dy(void);
/* While a menu owns the mouse, wheel ticks and mouse button edges are separate
 * from volume/confirm actions. Enabling or disabling discards old ticks. */
void game_menu_mouse(int on);
int game_menu_wheel(void);
int game_menu_click(void);         /* NN_MOUSE_LEFT / NN_MOUSE_RIGHT edges */
/* Its left-right motion since the last call (> 0: right), and the buttons
 * held now (NN_MOUSE_*). */
int game_mouse_dx(void);
unsigned game_mouse_buttons(void);
/* Vox server form: consume a left-button down edge, even if already released. */
int game_server_click(void);
/* The board's knob (VR1): its last position 0-4095, or -1 before any. */
int game_knob(void);
/* Keypad key 1-9 as `action` instead of its usual one, for this game. */
void game_pad_map(unsigned key, unsigned action);
/* Typing: while on, letters and digits are text, not actions (so W A S D
 * and q type), and game_typed returns what was typed since the last call:
 * those characters, '\b' for Backspace and '\t' for Tab. */
enum { GAME_TYPE_SERVER = 3, GAME_TYPE_VOX_FORM = 4 };  /* Vox server form, not the field editor */
void game_typing(int on);
int  game_typed(char *out, int max);
/* Show the picture, then wait until `at` (sys_uptime ms) reading the keys;
 * or only wait. */
void game_show_until(uint32_t at);
void game_wait_until(uint32_t at);

/* Streaming alternative: write page i (0..7) without linking the full
 * framebuffer. The synchronous write releases the page on return. */
void game_write_page(int i, const uint8_t page[GAME_W]);
void game_page_text(uint8_t page[GAME_W], int x, const char *s, int big);

/* The picture itself: GAME_W x GAME_H in /dev/lcd's layout (byte x + 128 * (y / 8),
 * bit y % 8, set is dark), for drawing it all at once. */
uint8_t *game_fb(void);
void game_clear(void);
void game_pixel(int x, int y, int on);
int  game_get(int x, int y);
void game_fill(int x, int y, int w, int h, int on);
void game_box(int x, int y, int w, int h);              /* an outline */
/* Text: small 3x5 (a character every 4 pixels) or big 5x7 (every 6); x < 0
 * centres it. The width it took. */
int  game_text(int x, int y, const char *s);
int  game_big(int x, int y, const char *s);
int  game_number(int x, int y, unsigned n);              /* small digits */

uint32_t game_rand(void);
/* Game over: shows the score and the best of this run over the picture, and
 * waits for quit (0) or any other key (1: play again). */
int  game_over(unsigned score, unsigned *best);

#endif
