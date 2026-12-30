/* Home+ native: textures made on the CPU: glyphs, text and High Contrast's scrims.
 * Everything is white or black with alpha, so a draw tints it; shapes and glass
 * are drawn by shaders (render.h), not textures. */
#ifndef HOMEPLUS_GFX_H
#define HOMEPLUS_GFX_H

#include "render.h"

/* Black gradient strip for scrims. vertical: alpha goes a0 (top) -> a1 (bottom);
 * otherwise left -> right. Stretch it over the area you want darkened. */
Tex *gfx_gradient(int vertical, float a0, float a1);

/* White line icons, each drawn once (cc_glyph keeps them): the chevron above the dock
 * (Up leads into the Top Shelf), and the Control Center's: its own glyph (two switches,
 * on the clock) and its controls'; and Settings'. */
enum { ICON_RECENTS, ICON_SETTINGS, ICON_CHEVRON, ICON_CONTROLS, ICON_POWER, ICON_WIFI, ICON_SCREEN_OFF,
       ICON_SOUND, ICON_TIMER, ICON_INPUT, ICON_ACCESS, ICON_ETHERNET, ICON_PICTURE, ICON_EYE,
       ICON_SOUND_MODE, ICON_BRIGHTNESS, ICON_ENERGY, ICON_GAME, ICON_HDR, ICON_AMBIENT, ICON_CAPTURE, ICON_PLUS,
       ICON_REMOTE, ICON_TILES, ICON_PERSON, ICON_INFO, ICON_TV,
       ICON_HOME, ICON_SLIDERS, ICON_TEXT, ICON_FOCUS, ICON_STILL, ICON_HAND, ICON_BACK, ICON_GLOBE,
       ICON_COUNT };
Tex *gfx_icon(int kind, int size);

/* ---- text ---- */

typedef struct Font Font;

Font *font_load(const char *path);
void font_free(Font *f);
/* Prefer Traditional Chinese (zh-Hant) glyph forms over Simplified (zh-Hans) in CJK fallbacks. */
void font_prefer_tc(int prefer_tc);

/* Renders UTF-8 text in white at the given pixel height. max_w > 0 truncates
 * with an ellipsis. Returns NULL for empty text. Asked for again, the same words in the
 * same font, size and room are the same texture (r_tex_share): a page of Settings made
 * again with one value changed renders that one. The last ones let go are kept for that. */
Tex *text_render(Font *f, float px, const char *utf8, int max_w, int *out_w, int *out_h);
void text_middle(Font *f, float px, const char *letter, float *x, float *y);
/* Lets go of the kept ones nobody shows (Home+ hides). */
void text_forget(void);
Tex *text_fit(Font *f, int px, int minimum, const char *s, int limit, int *w, int *h);
int text_width(Font *f, float px, const char *utf8);

/* The next line of a text that fits w px: from, cut between words or, in Chinese and Japanese, between two characters
 * (not before closing punctuation, nor after opening). If its first word alone is wider, that's the line (text_render
 * cuts it). With last set, the line ends in an ellipsis if the text goes on. Written to line (cap bytes: a longer line is
 * cut between two characters); returns where the next line starts. */
const char *text_wrap(Font *f, float px, int w, const char *from, char *line, size_t cap, int last);
/* Preview's text-places log: hold per-line notes while drawing a wrapped block, then note the block once with its line budget. */
void text_note_hold(int on);
void text_note_wrap(const Font *f, float px, int max_w, int max_lines, int cut, const char *utf8);

#endif
