/* The game's own 8x12 menu/dialog font, decoded from the ROM at startup.
 *
 * Nothing from the ROM is shipped in the repo: game_font_init() reads the
 * glyphs out of the ROM image the app already loads (romfs) and builds an
 * RGBA8 atlas of white glyphs plus their 1 px outlines, so text can be
 * tinted any colour. Drawn monospaced (8 px) with an outline, the way the
 * game's menus draw it.
 */
#ifndef SMRPG_BOTTOMSCREEN_GAME_FONT_H
#define SMRPG_BOTTOMSCREEN_GAME_FONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <citro2d.h>

#define GAME_FONT_H 12

/* Decode the font from a headerless SMRPG (USA) ROM image. Must run after
 * C3D_Init. Returns false if the ROM is too small; text then draws nothing. */
bool game_font_init(const uint8_t *rom, size_t size);
void game_font_fini(void);
bool game_font_ok(void);

/* Raw font codes (as the game stores text, e.g. item names with their
 * icon byte in front). Trailing spaces are not trimmed. */
int game_font_codes_width(const uint8_t *codes, int n);
int game_font_draw_codes(const uint8_t *codes, int n, float x, float y, float scale,
                         u32 color, u32 outline);

/* Width in pixels of str at scale 1. */
int game_font_width(const char *str);

/* Draw str with its top-left at (x, y), scale 1 or 2 (nearest). A 1 px
 * outline is drawn in `outline` unless it is 0. Returns the drawn width. */
int game_font_draw(const char *str, float x, float y, float scale, u32 color, u32 outline);

#endif
