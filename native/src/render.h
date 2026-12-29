/* Home+ native: a small GLES2 renderer with shaders for shapes and Liquid Glass.
 *
 * SDL only provides the window, the GL context and vsync. Everything is drawn
 * in a fixed logical space (1920x1080) whatever the target, one quad per call:
 * a frame is a few dozen draws. Glass refracts a "backdrop": a half-resolution
 * copy of whatever is behind it, drawn between r_backdrop_begin/end, which
 * also builds the blurred versions the glass samples. Glass is clear unless
 * what's on it needs help to stay legible. */
#ifndef HOMEPLUS_RENDER_H
#define HOMEPLUS_RENDER_H

#include <SDL.h>

typedef struct Tex {
    unsigned id;
    int w, h;
    unsigned serial; /* unique for the texture's life (a freed one's memory may come back as another) */
    int alpha;       /* it's only an alpha (r_tex_alpha), drawn in white */
    int shared;      /* how many have it besides the first (r_tex_share) */
} Tex;

/* Call before SDL_CreateWindow: asks for an OpenGL ES 2.0 context. */
void r_gl_attributes(void);
/* Creates the context and render targets. 0 on failure. Each program is made as it's first drawn with. */
int r_init(SDL_Window *win, int logical_w, int logical_h);
/* Makes one of the programs nothing has drawn with yet (1; 0: there are none), at rest, so none is made between
 * two frames later. */
int r_warm(void);
/* How many there are so far, how many of them came compiled from the file (programs.h), and how long they all took */
int r_programs(double *ms, int *loaded);
/* The start went well as far as the programs go: what was read of the file is let go */
void r_programs_settled(void);
/* Once r_warm has nothing left: puts the programs together for the next start, one step a call (0: there's nothing to do).
 * *file, malloc'd, is set on the last one, if there's something to save. */
int r_programs_file(unsigned char **file, size_t *len);
void r_shutdown(void);

void r_frame_begin(Uint8 r, Uint8 g, Uint8 b); /* screen target, cleared */
void r_present(void);
/* Shifts everything drawn on screen by (dx, dy) logical px: the OLED pixel
 * orbit. What the glass refracts stays put, so the two stay aligned. */
void r_set_offset(float dx, float dy);
/* Moves what's drawn next by (dx, dy) logical pixels, on any target; (0, 0) resets it. */
void r_translate(float dx, float dy);
void r_transform(float scale, float dx, float dy); /* scale logical coordinates, then translate */

/* RGBA8, straight alpha. */
Tex *r_tex(const unsigned char *rgba, int w, int h);
/* The same a part (about 1 MB) at a time, for between the frames of an animation: t NULL starts it, *rows says how many
 * are in, and it's not to be drawn before that's h. (NULL with *rows at h: there's no memory for it.) */
Tex *r_tex_part(Tex *t, const unsigned char *rgba, int w, int h, int *rows);
/* One byte a pixel, the alpha of something white (text, glyphs): r_image gives it its colour. */
Tex *r_tex_alpha(const unsigned char *alpha, int w, int h);
/* The same texture for one more owner: it's let go once each has freed it. */
Tex *r_tex_share(Tex *t);
void r_tex_free(Tex **t);
/* What the textures and the render targets hold (4 bytes a pixel, or 1; the driver adds its own), and how
 * many textures there are. */
size_t r_texture_bytes(int *count);
size_t r_target_bytes(void);

/* Textured quad tinted by rgba; radius > 0 rounds its corners. */
void r_image(const Tex *t, float x, float y, float w, float h, Uint8 r, Uint8 g, Uint8 b, Uint8 a, float radius);
/* Only the part of it from u0 to u1 (0..1, across), drawn into the rect: text that scrolls. */
void r_image_part(const Tex *t, float x, float y, float w, float h, float u0, float u1, Uint8 r, Uint8 g, Uint8 b, Uint8 a);
/* An app icon's logo in a look other than its own colours. mono: in one colour (r, g, b): the
 * ink that stood out most from the icon's background solid, the rest down to `faint` (0..1)
 * opaque; ref is that background's luminance (< 0: none, the ink's own luminance counts) and
 * span the most any ink stood out. Else, for a dark tile: its own colours, with a light icon's
 * (ref > 0.5) grey and black ink turned light, and grey ink into (r, g, b) as much as ink (0..1) says. */
typedef struct {
    int mono;
    float ref, span, faint, ink;
    Uint8 r, g, b;
} LogoLook;
void r_logo(const Tex *t, float x, float y, float w, float h, float radius, const LogoLook *l, Uint8 a);
/* Same, scaled to cover the rect and cropped (biased upward, like the shelf art). */
void r_cover(const Tex *t, float x, float y, float w, float h, Uint8 a, float radius);
/* ...and darkened as it's drawn (shade of 255), with no fill over what's behind it */
void r_cover_shaded(const Tex *t, float x, float y, float w, float h, Uint8 shade, Uint8 a);
/* The Top Shelf's picture over the whole target, as r_cover places it (t NULL: a plain colour, r, g, b), as strong as a,
 * with its scrims (0..1: how strong they are): the gradients of black at the bottom, the left and the top that keep
 * what's on it readable. They're worked out as the picture is drawn: as layers of their own over it, over a black fill,
 * they had each of the screen's pixels shaded three times and more. first: nothing is under it but the colour the
 * target was cleared to, so it's drawn opaque, that colour worked in; else it's blended over another of these. */
void r_shelf(const Tex *t, Uint8 r, Uint8 g, Uint8 b, Uint8 a, int first, float scrims);
/* Rounded rect (radius = h/2 for a capsule). stroke > 0 draws only a ring that
 * fades from top_a at the top edge to bottom_a at the bottom (both 0..1). */
void r_shape(float x, float y, float w, float h, float radius, Uint8 r, Uint8 g, Uint8 b, Uint8 a,
             float stroke, float top_a, float bottom_a);
/* Soft shadow of a rounded rect: blur in px, offset dy, alpha 0..1. */
void r_shadow(float x, float y, float w, float h, float radius, float blur, float dy, float alpha);
/* The same under something opaque of that shape: only what shows around it is drawn (a big panel's
 * shadow is most of a screen to fill). */
void r_shadow_under(float x, float y, float w, float h, float radius, float blur, float dy, float alpha);
/* Plain fill over the whole target (scrims, dimming). */
void r_fill(Uint8 r, Uint8 g, Uint8 b, Uint8 a);

/* Everything drawn between these lands in a backdrop glass refracts (and its blurred copy):
 * 0 the Top Shelf's picture, what the home screen's glass refracts; 1 the whole scene, what
 * overlays' glass refracts. Both are drawn before the screen, so it's drawn in one go: a tiled
 * GPU stopping halfway through the screen for a backdrop stores it and loads it back. */
void r_backdrop_begin(int which);
void r_backdrop_end(void);
/* What's drawn between these is only noted, not drawn: r_backdrop_unchanged says whether it's what
 * backdrop `which` holds already, so drawing it (and its blur, most of what a frame costs the C3's
 * GPU) can be skipped. When it isn't, the backdrop is to be drawn now (it's taken as holding it). */
void r_backdrop_note(void);
int r_backdrop_unchanged(int which);
unsigned r_backdrops_drawn(int which); /* how often each has been drawn */
/* The backdrop glass and r_backdrop_image use from now on. */
void r_use_backdrop(int which);
/* Lets go of the render targets (the backdrops, their blurred copies and the blur's steps) while
 * nothing is drawn; the next r_backdrop_begin makes them again, and both backdrops are drawn anew.
 * Returns the bytes let go (0: they were already). */
size_t r_targets_release(void);

/* The backdrop itself over the whole screen (blurred: the soft copy), e.g. a
 * blurred background behind content that should stand out; dim darkens it as a
 * black fill that strong over it would. Opaque, it covers what's under it. */
void r_backdrop_image(int blurred, Uint8 alpha, Uint8 dim);

typedef struct {
    float x, y, w, h, radius;
    float legible;           /* 0..1: content on it must stay readable, so blur and dim the
                                backdrop where it's busy or bright; 0 = always fully clear */
    float lens;              /* 0..1 how strongly it bends light; animate it to appear/disappear */
    float light_x, light_y;  /* direction the light comes from (normalised); default top-left */
    float focus;             /* 0..1 illumination when focused */
    float alpha;             /* 0..1 */
    Uint8 tr, tg, tb, ta;    /* tint mixed over the glass */
    float blurred, dimmed;   /* what it sits on, as shown: blurred (0..1) and dimmed (0..1) next to the
                                backdrop it refracts; 0, 0: the backdrop itself */
} Glass;
void r_glass(const Glass *g);
/* The light glass catches (r_glass's rim glint, glow and shade, the light coming from light_x, light_y) over
 * something opaque of that shape that isn't glass: a tile in its icon's own colours, with focus 0..1. */
void r_sheen(float x, float y, float w, float h, float radius, float light_x, float light_y, float focus);

/* Reads the screen as RGBA8, top row first; buf holds w*h*4 of the drawable. */
int r_read_pixels(unsigned char *buf, int *w, int *h);

/* The GPU's own time for what's drawn between r_gpu_begin and r_gpu_end (a frame), where the
 * driver can say (GL_EXT_disjoint_timer_query: r_gpu_timer() is 1, and starts it). Frames come
 * back in order a few frames later: r_gpu_result gives the next one's time in µs, -1 while it
 * isn't in (wait: until it is), -2 when the GPU lost it (a disjoint: its clock changed). */
int r_gpu_timer(void);
void r_gpu_begin(void);
void r_gpu_end(void);
long r_gpu_result(int wait);
/* GL_RENDERER (0), GL_VERSION (1), or what the driver can do with shader programs that a quicker start could use (2) */
const char *r_gl_info(int what);
/* Waits until the GPU has done everything asked of it so far. */
void r_finish(void);

#endif
