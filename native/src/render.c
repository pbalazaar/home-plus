/* Home+ native: GLES2 renderer. See render.h. */
#include "render.h"
#include "programs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The vendored Khronos headers give us types and enums; the functions are
 * looked up at run time, so the binary doesn't link against GL at all. */
#include "SDL_opengles2_khrplatform.h"
#include "SDL_opengles2_gl2platform.h"
#include "SDL_opengles2_gl2.h"
#include "SDL_opengles2_gl2ext.h"

#define GL_FUNCS(X)                                                                                         \
    X(ActiveTexture) X(AttachShader) X(BindAttribLocation) X(BindBuffer) X(BindFramebuffer) X(BindTexture)   \
    X(BlendFuncSeparate) X(BufferData) X(CheckFramebufferStatus) X(Clear) X(ClearColor) X(CompileShader)     \
    X(CreateProgram) X(CreateShader) X(DeleteBuffers) X(DeleteFramebuffers) X(DeleteProgram) X(DeleteShader) \
    X(DeleteTextures) X(Disable)                                                                            \
    X(DrawArrays) X(Enable)                                                                                 \
    X(Finish)                                                                                               \
    X(EnableVertexAttribArray) X(FramebufferTexture2D) X(GenBuffers) X(GenFramebuffers) X(GenTextures)       \
    X(GetIntegerv) X(GetProgramInfoLog) X(GetProgramiv) X(GetShaderInfoLog) X(GetShaderiv) X(GetString)     \
    X(GetUniformLocation)                                                                                   \
    X(LinkProgram) X(PixelStorei) X(ReadPixels) X(ShaderSource) X(TexImage2D) X(TexParameteri) X(TexSubImage2D) \
    X(Uniform1f) X(Uniform1i) X(Uniform2f) X(Uniform4f) X(UseProgram) X(VertexAttribPointer) X(Viewport)

static struct {
#define X(n) __typeof__(gl##n) *n;
    GL_FUNCS(X)
#undef X
} gl;

/* ------------------------------------------------------------------ shaders */

static const char *VS =
    "attribute vec2 a_pos;\n"
    "uniform vec4 u_rect;\n"  /* x, y, w, h in logical px */
    "uniform vec2 u_view;\n"  /* logical size */
    "uniform vec4 u_uv;\n"    /* u0, v0, u1, v1 */
    "uniform vec2 u_offset;\n" /* OLED pixel orbit: moves the picture, not what glass samples */
    "uniform vec4 u_transform;\n" /* scale, then translation in logical px */
    "varying vec2 v_uv;\n"
    "varying vec2 v_px;\n"
    "varying vec2 v_scene;\n"
    "void main() {\n"
    "    vec2 p = u_rect.xy + a_pos * u_rect.zw;\n"
    "    v_px = p;\n"
    "    v_uv = mix(u_uv.xy, u_uv.zw, a_pos);\n"
    "    v_scene = p * u_transform.x + u_transform.yz;\n"
    "    vec2 q = v_scene + u_offset;\n"
    "    gl_Position = vec4(q.x / u_view.x * 2.0 - 1.0, 1.0 - q.y / u_view.y * 2.0, 0.0, 1.0);\n"
    "}\n";

/* shared by the fragment shaders: precision, varyings, rounded-box distance */
static const char *FS_HEAD =
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "precision highp float;\n"
    "#else\n"
    "precision mediump float;\n"
    "#endif\n"
    "varying vec2 v_uv;\n"
    "varying vec2 v_px;\n"
    "float sd_round(vec2 p, vec2 b, float r) {\n"
    "    vec2 q = abs(p) - b + r;\n"
    "    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n"
    "}\n";

static const char *FS_TEX =
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_color;\n"
    "uniform vec4 u_rect;\n"
    "uniform float u_radius;\n"
    "uniform float u_white;\n" /* 1: the texture is only an alpha (r_tex_alpha), which reads as black: white instead */
    "void main() {\n"
    "    vec4 c = texture2D(u_tex, v_uv);\n"
    "    c.rgb = max(c.rgb, u_white);\n"
    "    c *= u_color;\n"
    "    if (u_radius > 0.0) {\n"
    "        vec2 h = u_rect.zw * 0.5;\n"
    "        c.a *= clamp(0.5 - sd_round(v_px - u_rect.xy - h, h, u_radius), 0.0, 1.0);\n"
    "    }\n"
    "    gl_FragColor = c;\n"
    "}\n";

/* An app icon's logo in a look (r_logo): in one colour, its strength from how far the ink stood
 * out from the icon's background; or for a dark tile, grey and black ink turned light. */
static const char *FS_LOGO =
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_color;\n" /* one colour: it; dark tile: the colour grey ink takes, a = how much */
    "uniform vec4 u_rect;\n"
    "uniform float u_radius;\n"
    "uniform vec4 u_mono;\n" /* 1 = one colour, the background's luminance, 1 / span, faint */
    "uniform float u_alpha;\n"
    "void main() {\n"
    "    vec4 t = texture2D(u_tex, v_uv);\n"
    "    float l = dot(t.rgb, vec3(0.299, 0.587, 0.114));\n"
    "    vec4 c;\n"
    "    if (u_mono.x > 0.5) {\n"
    "        float k = clamp((u_mono.y < 0.0 ? l : abs(l - u_mono.y)) * u_mono.z, 0.0, 1.0);\n"
    "        c = vec4(u_color.rgb, t.a * mix(u_mono.w, 1.0, k));\n"
    "    } else {\n"
    "        float s = max(t.r, max(t.g, t.b)) - min(t.r, min(t.g, t.b));\n"
    "        float v = u_mono.y > 0.5 ? 1.0 - l : l;\n" /* a light icon's dark ink turns light */
    "        vec3 ink = mix(vec3(v), u_color.rgb * (0.6 + 0.4 * v), u_color.a);\n"
    "        c = vec4(mix(t.rgb, ink, 1.0 - smoothstep(0.08, 0.25, s)), t.a);\n"
    "    }\n"
    "    c.a *= u_alpha;\n"
    "    if (u_radius > 0.0) {\n"
    "        vec2 h = u_rect.zw * 0.5;\n"
    "        c.a *= clamp(0.5 - sd_round(v_px - u_rect.xy - h, h, u_radius), 0.0, 1.0);\n"
    "    }\n"
    "    gl_FragColor = c;\n"
    "}\n";

static const char *FS_SHAPE =
    "uniform vec4 u_color;\n"
    "uniform vec4 u_rect;\n"
    "uniform float u_radius;\n"
    "uniform float u_stroke;\n"
    "uniform vec2 u_grad;\n" /* ring alpha at the top, at the bottom */
    "void main() {\n"
    "    vec2 h = u_rect.zw * 0.5;\n"
    "    float d = sd_round(v_px - u_rect.xy - h, h, u_radius);\n"
    "    float a = clamp(0.5 - d, 0.0, 1.0);\n"
    "    if (u_stroke > 0.0) {\n"
    "        a -= clamp(0.5 - (d + u_stroke), 0.0, 1.0);\n"
    "        a *= mix(u_grad.x, u_grad.y, clamp((v_px.y - u_rect.y) / u_rect.w, 0.0, 1.0));\n"
    "    }\n"
    "    gl_FragColor = vec4(u_color.rgb, u_color.a * a);\n"
    "}\n";

static const char *FS_SHADOW =
    "uniform vec4 u_color;\n"
    "uniform vec4 u_shape;\n" /* the rect casting the shadow */
    "uniform float u_radius;\n"
    "uniform float u_blur;\n"
    "void main() {\n"
    "    vec2 h = u_shape.zw * 0.5;\n"
    "    float d = sd_round(v_px - u_shape.xy - h, h, u_radius);\n"
    "    float a = 1.0 - smoothstep(-u_blur * 0.5, u_blur, d);\n"
    "    gl_FragColor = vec4(u_color.rgb, u_color.a * a * a);\n"
    "}\n";

/* The Top Shelf's picture and its scrims in one (r_shelf): gradients of black, eased at both ends so no edge shows,
 * over the bottom 45% (as strong as 0.6), the left 1150 px (0.72) and the top 280 px (0.45). */
static const char *FS_SHELF =
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_color;\n"
    "uniform vec4 u_under;\n" /* what it's drawn over, for a layer that's opaque (a: 1; 0: it's blended) */
    "uniform float u_alpha;\n" /* how strong the scrims are */
    "void main() {\n"
    "    vec3 t = clamp(vec3(v_px.y - 594.0, 1150.0 - v_px.x, 280.0 - v_px.y) / vec3(486.0, 1150.0, 280.0), 0.0, 1.0);\n"
    "    vec3 lit = 1.0 - t * t * (3.0 - 2.0 * t) * vec3(0.6, 0.72, 0.45) * u_alpha;\n"
    "    vec4 c = texture2D(u_tex, v_uv) * u_color;\n"
    "    c = mix(c, vec4(mix(u_under.rgb, c.rgb, c.a), 1.0), u_under.a);\n"
    "    gl_FragColor = vec4(c.rgb * (lit.x * lit.y * lit.z), c.a);\n"
    "}\n";

/* Dual-filter (Kawase) blur: cheap, wide, and stable when things move. */
static const char *FS_DOWN =
    "uniform sampler2D u_tex;\n"
    "uniform vec2 u_halfpix;\n"
    "void main() {\n"
    "    vec4 s = texture2D(u_tex, v_uv) * 4.0;\n"
    "    s += texture2D(u_tex, v_uv - u_halfpix);\n"
    "    s += texture2D(u_tex, v_uv + u_halfpix);\n"
    "    s += texture2D(u_tex, v_uv + vec2(u_halfpix.x, -u_halfpix.y));\n"
    "    s += texture2D(u_tex, v_uv - vec2(u_halfpix.x, -u_halfpix.y));\n"
    "    gl_FragColor = s / 8.0;\n"
    "}\n";

static const char *FS_UP =
    "uniform sampler2D u_tex;\n"
    "uniform vec2 u_halfpix;\n"
    "void main() {\n"
    "    vec2 o = u_halfpix;\n"
    "    vec4 s = texture2D(u_tex, v_uv + vec2(-o.x * 2.0, 0.0));\n"
    "    s += texture2D(u_tex, v_uv + vec2(-o.x, o.y)) * 2.0;\n"
    "    s += texture2D(u_tex, v_uv + vec2(0.0, o.y * 2.0));\n"
    "    s += texture2D(u_tex, v_uv + vec2(o.x, o.y)) * 2.0;\n"
    "    s += texture2D(u_tex, v_uv + vec2(o.x * 2.0, 0.0));\n"
    "    s += texture2D(u_tex, v_uv + vec2(o.x, -o.y)) * 2.0;\n"
    "    s += texture2D(u_tex, v_uv + vec2(0.0, -o.y * 2.0));\n"
    "    s += texture2D(u_tex, v_uv + vec2(-o.x, -o.y)) * 2.0;\n"
    "    gl_FragColor = s / 12.0;\n"
    "}\n";

/* Liquid Glass: bends the backdrop most at the rim (lensing). Clear glass stays
 * clear; glass that carries text or icons (u_legible) blurs evenly, since
 * blurring only the busy spots broke photos into patches, and over bright
 * content it dims (Apple's 35%), just enough to keep that content readable.
 * A thin rim catches the light. Past the bevel (most of a big panel) none of
 * the rim's work changes a pixel, so it's skipped there: the same picture for
 * a quarter of the work, where the dock and a sheet filled the C3's GPU. */
static const char *FS_GLASS =
    "varying vec2 v_scene;\n"
    "uniform sampler2D u_sharp;\n"
    "uniform sampler2D u_soft;\n"
    "uniform vec4 u_rect;\n"
    "uniform vec2 u_view;\n"
    "uniform float u_radius;\n"
    "uniform float u_lens;\n"
    "uniform float u_legible;\n"
    "uniform vec2 u_light;\n" /* direction the light comes from */
    "uniform float u_focus;\n"
    "uniform vec4 u_tint;\n"
    "uniform float u_alpha;\n"
    "uniform vec2 u_behind;\n" /* what it sits on, as shown: how blurred, and how bright next to the backdrop */
    "vec2 to_uv(vec2 p) { return vec2(p.x / u_view.x, 1.0 - p.y / u_view.y); }\n"
    "void main() {\n"
    "    vec2 h = u_rect.zw * 0.5;\n"
    "    vec2 p = v_px - u_rect.xy - h;\n"
    "    float d = sd_round(p, h, u_radius);\n"
    "    float mask = clamp(0.5 - d, 0.0, 1.0);\n"
    "    if (mask <= 0.0) discard;\n"
    "    float depth = -d;\n"
    "    float band = clamp(min(h.x, h.y) * 0.9, 6.0, 24.0);\n" /* width of the rounded bevel: narrow, like tvOS's */
    "    vec3 col;\n"
    "    float bevel = 0.0, facing = 0.0, rim = 0.0;\n"
    "    if (depth < band) {\n"
    "        vec2 n = vec2(sd_round(p + vec2(1.0, 0.0), h, u_radius) - sd_round(p - vec2(1.0, 0.0), h, u_radius),\n"
    "                      sd_round(p + vec2(0.0, 1.0), h, u_radius) - sd_round(p - vec2(0.0, 1.0), h, u_radius));\n"
    "        n /= max(length(n), 0.0001);\n" /* outward normal */
    "        float t = clamp(1.0 - depth / band, 0.0, 1.0);\n" /* 1 at the rim, 0 past the bevel */
    "        bevel = t * t;\n" /* a gentle profile: the picture bends without smearing into streaks */
    "        vec2 sp = v_scene - n * (bevel * band * 0.9 * u_lens);\n" /* sample further in: the edge magnifies */
    "        vec2 uv = to_uv(sp);\n"
    "        col = texture2D(u_soft, uv).rgb;\n"
    "        float clear = (1.0 - max(u_legible, bevel * 0.35)) * (1.0 - u_behind.x);\n"
    "        if (clear > 0.0) {\n" /* clear glass: the sharp backdrop, its colours split in the bevel (faintly: Apple's are) */
    "            vec2 duv = vec2(n.x / u_view.x, -n.y / u_view.y) * (bevel * 4.0 * u_lens);\n"
    "            vec3 sharp = vec3(texture2D(u_sharp, uv + duv).r, texture2D(u_sharp, uv).g, texture2D(u_sharp, uv - duv).b);\n"
    "            col = mix(col, sharp, clear);\n"
    "        }\n"
    "        facing = dot(n, u_light);\n"
    "        rim = 1.0 - smoothstep(0.0, 2.5, depth);\n"
    "    } else {\n" /* past the bevel (and the rim, at most 2.5 px in): the backdrop straight through */
    "        vec2 uv = to_uv(v_scene);\n"
    "        col = texture2D(u_soft, uv).rgb;\n"
    "        float clear = (1.0 - u_legible) * (1.0 - u_behind.x);\n"
    "        if (clear > 0.0) col = mix(col, texture2D(u_sharp, uv).rgb, clear);\n"
    "    }\n"
    "    col *= u_behind.y;\n"
    "    col *= 1.0 - 0.10 * bevel * u_legible;\n" /* saturated tiles pulled into the rim stay quiet */
    "    float lum = dot(col, vec3(0.299, 0.587, 0.114));\n"
    "    col *= 1.0 - 0.35 * smoothstep(0.35, 0.75, lum) * (0.5 + 0.5 * u_legible);\n"
    "    col = mix(col, u_tint.rgb, u_tint.a);\n"
    /* a faint rim, even all round; it only flares where it faces the light (a corner,
     * with light from a corner), with a weaker glint on the far side. No band of
     * light along the top: tvOS's dock has none. */
    "    float lit = max(facing, 0.0), back = max(-facing, 0.0);\n"
    "    lit *= lit * lit; lit *= lit; back *= back * back; back *= back;\n"
    "    float spec = rim * (0.10 + 0.40 * lit + 0.15 * back);\n"
    "    col += spec * (0.85 + 0.45 * u_focus);\n"
    "    if (u_focus > 0.0) {\n" /* lit from within when focused: a soft glow toward the light, with no edge */
    "        vec2 g = p / h - u_light * 0.45;\n"
    "        col += u_focus * 0.12 * exp(-1.5 * dot(g, g));\n"
    "    }\n"
    "    col *= 1.0 - 0.16 * bevel * max(-facing, 0.0);\n" /* the bevel away from the light falls into shade */
    "    gl_FragColor = vec4(min(col, vec3(1.0)), mask * u_alpha);\n"
    "}\n";

/* The light Liquid Glass catches, for a tile that isn't glass (its icon's own colours, or dark), drawn over it
 * while it has focus: FS_GLASS's own light, the rim's glint where it faces the light and a fainter one opposite,
 * the glow toward the light and the bevel away from it in shade. Blended ONE, SRC_ALPHA: what's under it is
 * shaded by the alpha and the light added, as the glass does to what it shows. */
static const char *FS_SHEEN =
    "uniform vec4 u_rect;\n"
    "uniform float u_radius;\n"
    "uniform vec2 u_light;\n"
    "uniform float u_focus;\n"
    "void main() {\n"
    "    vec2 h = u_rect.zw * 0.5;\n"
    "    vec2 p = v_px - u_rect.xy - h;\n"
    "    float d = sd_round(p, h, u_radius);\n"
    "    float mask = clamp(0.5 - d, 0.0, 1.0);\n"
    "    if (mask <= 0.0) discard;\n"
    "    float depth = -d, band = clamp(min(h.x, h.y) * 0.9, 6.0, 24.0);\n"
    "    float bevel = 0.0, facing = 0.0, rim = 0.0;\n"
    "    if (depth < band) {\n"
    "        vec2 n = vec2(sd_round(p + vec2(1.0, 0.0), h, u_radius) - sd_round(p - vec2(1.0, 0.0), h, u_radius),\n"
    "                      sd_round(p + vec2(0.0, 1.0), h, u_radius) - sd_round(p - vec2(0.0, 1.0), h, u_radius));\n"
    "        float t = clamp(1.0 - depth / band, 0.0, 1.0);\n"
    "        bevel = t * t;\n"
    "        facing = dot(n / max(length(n), 0.0001), u_light);\n"
    "        rim = 1.0 - smoothstep(0.0, 2.5, depth);\n"
    "    }\n"
    "    float lit = max(facing, 0.0), away = max(-facing, 0.0), back = away;\n"
    "    lit *= lit * lit; lit *= lit; back *= back * back; back *= back;\n"
    "    vec2 g = p / h - u_light * 0.45;\n"
    "    float light = rim * (0.10 + 0.40 * lit + 0.15 * back) * (0.85 + 0.45 * u_focus) + u_focus * 0.12 * exp(-1.5 * dot(g, g));\n"
    "    float shade = 1.0 - 0.16 * bevel * away, k = clamp(u_focus, 0.0, 1.0) * mask;\n"
    "    gl_FragColor = vec4(vec3(light * shade * k), 1.0 - (1.0 - shade) * k);\n"
    "}\n";

/* ------------------------------------------------------------------ state */

typedef struct {
    GLuint id;
    const char *fs; /* its fragment shader; NULL once it has failed to compile */
    GLint rect, view, uv, offset, transform, color, radius, tex, stroke, grad, shape, blur, halfpix;
    GLint sharp, soft, lens, legible, light, focus, tint, alpha, mono, behind, under, white;
    float off_x, off_y, uv_cur[4];
    float scale, dx, dy;
    int off_set, white_cur, n; /* n: its place in ALL_PROGS */
} Prog;

typedef struct {
    GLuint fbo, tex;
    int w, h;
} Target;

enum { BD_W = 960, BD_H = 540 };

static struct {
    SDL_Window *win;
    SDL_GLContext ctx;
    int lw, lh;         /* logical size */
    int dw, dh;         /* drawable size */
    float orbit_x, orbit_y; /* OLED pixel orbit, screen only */
    float tx, ty;           /* r_translate(), on every target */
    float scale, dx, dy;    /* r_transform(), including the glass's sample coordinates */
    float ox, oy;       /* offset for the current target */
    float bare[3];      /* the colour it was cleared to */
    Prog tex, logo, shape, shadow, shelf, down, up, glass, sheen;
    Prog *cur;
    int made, loaded;   /* how many programs there are, those of them that came from the file, and the ms they all took */
    double made_ms;
    int active_unit, vp_w, vp_h;
    GLuint bound_tex[2], cur_fbo;
    GLuint quad;
    Tex white;          /* 1x1, for untextured image draws */
    Target backdrop[2], soft[2]; /* what glass refracts, and its blurred copy: the Top Shelf's picture; the scene */
    Target d1, d2, d3, u2;       /* the blur's steps */
    int targets;                 /* they're made (r_targets_release lets them go) */
    size_t tex_bytes;            /* what the textures hold (r_tex), and how many there are */
    int textures;
    int drawing, used;           /* the backdrop being drawn; the one glass refracts */
    Uint64 print[2];             /* each backdrop's fingerprint: what was drawn into it */
    int held[2];                 /* (it holds what its fingerprint says) */
    unsigned drawn[2], serial;   /* how often each was drawn; the last texture's serial */
} R;

/* Noting what would be drawn instead of drawing it (r_backdrop_note): each draw's kind, texture,
 * numbers and where it's moved go into a fingerprint of the picture (FNV-1a). */
static struct {
    int on;
    Uint64 h;
} H;

static void note(const void *p, size_t n)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) H.h = (H.h ^ b[i]) * 1099511628211ULL;
}

static int noting(unsigned kind, const Tex *t, const float *v, int n)
{
    if (!H.on) return 0;
    unsigned id[2] = { kind, t ? t->serial : 0 };
    float at[] = { R.tx, R.ty, R.scale, R.dx, R.dy };
    note(id, sizeof id);
    note(at, sizeof at);
    note(v, (size_t)n * sizeof *v);
    return 1;
}

static GLuint compile(GLenum kind, const char *src1, const char *src2)
{
    GLuint s = gl.CreateShader(kind);
    const char *srcs[2] = { src1, src2 ? src2 : "" };
    gl.ShaderSource(s, 2, srcs, NULL);
    gl.CompileShader(s);
    GLint ok = 0;
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        gl.GetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "homeplus: shader: %s\n", log);
        gl.DeleteShader(s);
        return 0;
    }
    return s;
}

/* The driver's own functions for a program's compiled form, where it has them (programs.h) */
static struct {
    void (GL_APIENTRYP get)(GLuint, GLsizei, GLsizei *, GLenum *, void *);
    void (GL_APIENTRYP load)(GLuint, GLenum, const void *, GLint);
    unsigned char *got[PROGRAMS_N]; /* what's to be saved, one after another (r_programs_file) */
    SavedProgram save[PROGRAMS_N];
    int next, settled, done;
} K;

/* p from the file: 1 if it's there and the driver takes it */
static int load_program(Prog *p)
{
    SavedProgram s;
    if (!K.load || !programs_get(p->n, &s)) return 0;
    GLint ok = 0;
    p->id = gl.CreateProgram();
    K.load(p->id, s.format, s.data, (GLint)s.len);
    gl.GetProgramiv(p->id, GL_LINK_STATUS, &ok);
    if (ok) return 1;
    gl.DeleteProgram(p->id);
    p->id = 0;
    programs_refused();
    return 0;
}

/* p from its source */
static int build_program(Prog *p)
{
    GLuint v = compile(GL_VERTEX_SHADER, VS, NULL), f = compile(GL_FRAGMENT_SHADER, FS_HEAD, p->fs);
    if (!v || !f) {
        if (v) gl.DeleteShader(v);
        if (f) gl.DeleteShader(f);
        return 0;
    }
    p->id = gl.CreateProgram();
    gl.AttachShader(p->id, v);
    gl.AttachShader(p->id, f);
    gl.BindAttribLocation(p->id, 0, "a_pos");
    gl.LinkProgram(p->id);
    gl.DeleteShader(v);
    gl.DeleteShader(f);
    GLint ok = 0;
    gl.GetProgramiv(p->id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        gl.GetProgramInfoLog(p->id, sizeof log, NULL, log);
        fprintf(stderr, "homeplus: link: %s\n", log);
        gl.DeleteProgram(p->id);
        p->id = 0;
        return 0;
    }
    return 1;
}

static int program(Prog *p)
{
    Uint64 t0 = SDL_GetPerformanceCounter();
    int loaded = load_program(p), made = loaded || build_program(p);
    p->fs = NULL;
    if (!made) return 0;
#define U(field, name) p->field = gl.GetUniformLocation(p->id, name);
    U(rect, "u_rect") U(view, "u_view") U(uv, "u_uv") U(offset, "u_offset") U(color, "u_color") U(radius, "u_radius")
    U(transform, "u_transform")
    U(tex, "u_tex") U(stroke, "u_stroke") U(grad, "u_grad") U(shape, "u_shape") U(blur, "u_blur")
    U(halfpix, "u_halfpix") U(sharp, "u_sharp") U(soft, "u_soft") U(lens, "u_lens")
    U(legible, "u_legible")
    U(light, "u_light") U(focus, "u_focus") U(tint, "u_tint") U(alpha, "u_alpha") U(mono, "u_mono")
    U(behind, "u_behind") U(under, "u_under") U(white, "u_white")
#undef U
    gl.UseProgram(p->id);
    R.cur = p;
    gl.Uniform2f(p->view, (float)R.lw, (float)R.lh);
    gl.Uniform4f(p->uv, 0, 0, 1, 1);
    p->uv_cur[0] = 0; p->uv_cur[1] = 0; p->uv_cur[2] = 1; p->uv_cur[3] = 1;
    gl.Uniform1i(p->tex, 0);
    gl.Uniform1i(p->sharp, 0);
    gl.Uniform1i(p->soft, 1);
    R.made++;
    R.loaded += loaded;
    R.made_ms += (SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency();
    return 1;
}

int r_programs(double *ms, int *loaded)
{
    *loaded = R.loaded;
    *ms = R.made_ms;
    return R.made;
}

/* Draws with p from now on. It's compiled the first time: the start is no longer than what the first frame draws
 * (r_warm makes the others while nothing moves). 0: it can't be. */
static int use(Prog *p)
{
    if (!p->id && (!p->fs || !program(p))) return 0;
    if (R.cur != p) {
        gl.UseProgram(p->id);
        R.cur = p;
    }
    return 1;
}

static void bind_tex(int unit, GLuint id)
{
    if (R.bound_tex[unit] == id) return;
    if (R.active_unit != unit) {
        gl.ActiveTexture(GL_TEXTURE0 + unit);
        R.active_unit = unit;
    }
    gl.BindTexture(GL_TEXTURE_2D, id);
    R.bound_tex[unit] = id;
}

static void forget_tex(GLuint id)
{
    if (!id) return;
    if (R.bound_tex[0] == id) R.bound_tex[0] = 0;
    if (R.bound_tex[1] == id) R.bound_tex[1] = 0;
}

static GLuint new_texture(int w, int h, const void *px, GLenum format)
{
    GLuint t;
    gl.GenTextures(1, &t);
    if (R.active_unit != 0) {
        gl.ActiveTexture(GL_TEXTURE0);
        R.active_unit = 0;
    }
    gl.BindTexture(GL_TEXTURE_2D, t);
    R.bound_tex[0] = t;
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.TexImage2D(GL_TEXTURE_2D, 0, (GLint)format, w, h, 0, format, GL_UNSIGNED_BYTE, px);
    return t;
}

static int target(Target *t, int w, int h)
{
    t->w = w;
    t->h = h;
    t->tex = new_texture(w, h, NULL, GL_RGBA);
    gl.GenFramebuffers(1, &t->fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    R.cur_fbo = t->fbo;
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    int ok = gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    R.cur_fbo = 0;
    return ok;
}

/* every program, in r_init's order of their shaders */
static Prog *const ALL_PROGS[] = { &R.tex, &R.logo, &R.shape, &R.shadow, &R.shelf, &R.down, &R.up, &R.glass, &R.sheen };
enum { NPROGS = sizeof ALL_PROGS / sizeof *ALL_PROGS };

int r_warm(void)
{
    static int next;
    while (next < NPROGS) {
        Prog *p = ALL_PROGS[next++];
        if (p->id) continue;
        use(p);
        return 1;
    }
    return 0;
}

/* Whether the driver can hand its programs out and take them back, and if so opens the file of those it did. They're good for
 * the same source and the same driver (one that changed and says nothing of it refuses them itself). */
static void find_programs(void)
{
    memset(&K, 0, sizeof K);
    GLint formats = 0;
    const char *ext = (const char *)gl.GetString(GL_EXTENSIONS), *version = (const char *)gl.GetString(GL_VERSION);
    int oes = ext && strstr(ext, "GL_OES_get_program_binary"), es3 = version && !strncmp(version, "OpenGL ES 3", 11);
    if (oes || es3) gl.GetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS_OES, &formats);
    if (formats > 0) {
        K.get = SDL_GL_GetProcAddress(oes ? "glGetProgramBinaryOES" : "glGetProgramBinary");
        K.load = SDL_GL_GetProcAddress(oes ? "glProgramBinaryOES" : "glProgramBinary");
    }
    if (!K.get || !K.load) {
        K.load = NULL;
        K.settled = K.done = 1;
        return;
    }
    static const GLenum DRIVER[] = { GL_VENDOR, GL_RENDERER, GL_VERSION, GL_SHADING_LANGUAGE_VERSION };
    uint64_t key = programs_hash(0, VS, strlen(VS) + 1);
    key = programs_hash(key, FS_HEAD, strlen(FS_HEAD) + 1);
    for (int i = 0; i < NPROGS; i++) key = programs_hash(key, ALL_PROGS[i]->fs, strlen(ALL_PROGS[i]->fs) + 1);
    for (int i = 0; i < 4; i++) {
        const char *s = (const char *)gl.GetString(DRIVER[i]);
        if (s) key = programs_hash(key, s, strlen(s) + 1);
    }
    programs_open(key, NPROGS);
}

void r_programs_settled(void)
{
    if (K.settled) return;
    K.settled = 1;
    programs_settled();
}

static void drop_saves(void)
{
    for (int i = 0; i < NPROGS; i++) free(K.got[i]);
    memset(K.got, 0, sizeof K.got);
    memset(K.save, 0, sizeof K.save);
    K.done = 1;
}

int r_programs_file(unsigned char **file, size_t *len)
{
    *file = NULL;
    if (K.done) return 0;
    r_programs_settled(); /* (they're all made, and drawn with) */
    if (!programs_wanted()) {
        K.done = 1;
        return 0;
    }
    if (K.next < NPROGS) { /* one a call: the driver may take a while over each */
        int i = K.next++;
        GLint size = 0;
        if (ALL_PROGS[i]->id) gl.GetProgramiv(ALL_PROGS[i]->id, GL_PROGRAM_BINARY_LENGTH_OES, &size);
        if (size <= 0 || size > PROGRAMS_MAX || !(K.got[i] = malloc((size_t)size))) return 1;
        GLsizei n = 0;
        GLenum format = 0;
        K.get(ALL_PROGS[i]->id, size, &n, &format, K.got[i]);
        if (n > 0 && n <= size) K.save[i] = (SavedProgram){ format, (uint32_t)n, K.got[i] };
        return 1;
    }
    int some = 0;
    for (int i = 0; i < NPROGS; i++) some |= K.save[i].len > 0;
    if (some) *file = programs_pack(K.save, NPROGS, len);
    drop_saves();
    return 1;
}

/* every render target, for making them and letting them go */
static Target *const ALL_TARGETS[] = { &R.backdrop[0], &R.backdrop[1], &R.soft[0], &R.soft[1], &R.d1, &R.d2, &R.d3, &R.u2 };
enum { NTARGETS = sizeof ALL_TARGETS / sizeof *ALL_TARGETS };

static void drop_targets(void)
{
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    R.cur_fbo = 0;
    for (int i = 0; i < NTARGETS; i++) {
        Target *t = ALL_TARGETS[i];
        if (t->fbo) gl.DeleteFramebuffers(1, &t->fbo);
        if (t->tex) {
            forget_tex(t->tex);
            gl.DeleteTextures(1, &t->tex);
        }
        t->fbo = t->tex = 0;
    }
    R.targets = 0;
    R.held[0] = R.held[1] = 0; /* (what they held is gone: both are drawn anew) */
}

static void bind_target(const Target *t);

/* the backdrops (cleared to black: until drawn, glass shows black through them) and the blur's steps */
static int make_targets(void)
{
    int ok = 1;
    for (int i = 0; i < 2; i++) {
        if (!target(&R.backdrop[i], BD_W, BD_H) || !target(&R.soft[i], BD_W / 2, BD_H / 2)) ok = 0;
        else {
            bind_target(&R.backdrop[i]);
            gl.ClearColor(0, 0, 0, 1);
            gl.Clear(GL_COLOR_BUFFER_BIT);
        }
    }
    ok = ok && target(&R.d1, BD_W / 2, BD_H / 2) && target(&R.d2, BD_W / 4, (BD_H + 3) / 4) &&
         target(&R.d3, BD_W / 8, (BD_H + 7) / 8) && target(&R.u2, BD_W / 4, (BD_H + 3) / 4);
    bind_target(NULL);
    if (!ok) {
        fprintf(stderr, "homeplus: render targets unavailable\n");
        drop_targets();
        return 0;
    }
    R.targets = 1;
    return 1;
}

static void bind_target(const Target *t)
{
    GLuint fbo = t ? t->fbo : 0;
    int vw = t ? t->w : R.dw, vh = t ? t->h : R.dh;
    if (R.cur_fbo != fbo) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        R.cur_fbo = fbo;
    }
    if (R.vp_w != vw || R.vp_h != vh) {
        gl.Viewport(0, 0, vw, vh);
        R.vp_w = vw;
        R.vp_h = vh;
    }
    if (t) {
        R.ox = R.oy = 0;
    } else {
        R.ox = R.orbit_x;
        R.oy = R.orbit_y;
    }
}

static void set_uv(Prog *p, float u0, float v0, float u1, float v1)
{
    if (p->uv_cur[0] == u0 && p->uv_cur[1] == v0 && p->uv_cur[2] == u1 && p->uv_cur[3] == v1) return;
    gl.Uniform4f(p->uv, u0, v0, u1, v1);
    p->uv_cur[0] = u0;
    p->uv_cur[1] = v0;
    p->uv_cur[2] = u1;
    p->uv_cur[3] = v1;
}

static void quad(Prog *p, float x, float y, float w, float h)
{
    float ox = R.ox + R.tx, oy = R.oy + R.ty;
    gl.Uniform4f(p->rect, x, y, w, h);
    if (!p->off_set || p->off_x != ox || p->off_y != oy) {
        gl.Uniform2f(p->offset, ox, oy);
        p->off_x = ox;
        p->off_y = oy;
        p->off_set = 1;
    }
    if (p->scale != R.scale || p->dx != R.dx || p->dy != R.dy) {
        gl.Uniform4f(p->transform, R.scale, R.dx, R.dy, 0);
        p->scale = R.scale;
        p->dx = R.dx;
        p->dy = R.dy;
    }
    gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* ------------------------------------------------------------------ setup */

void r_gl_attributes(void)
{
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
}

int r_init(SDL_Window *win, int logical_w, int logical_h)
{
    R.win = win;
    R.lw = logical_w;
    R.lh = logical_h;
    R.scale = 1;
    R.ctx = SDL_GL_CreateContext(win);
    if (!R.ctx) {
        fprintf(stderr, "homeplus: GL context: %s\n", SDL_GetError());
        return 0;
    }
    SDL_GL_MakeCurrent(win, R.ctx);
    SDL_GL_SetSwapInterval(1);
#define X(n)                                                                  \
    if (!(gl.n = (__typeof__(gl.n))SDL_GL_GetProcAddress("gl" #n))) {         \
        fprintf(stderr, "homeplus: missing gl" #n "\n");                     \
        return 0;                                                             \
    }
    GL_FUNCS(X)
#undef X
    SDL_GL_GetDrawableSize(win, &R.dw, &R.dh);
    R.vp_w = R.vp_h = -1;
    R.cur_fbo = 0;
    R.active_unit = 0;
    R.bound_tex[0] = R.bound_tex[1] = 0;
    gl.ActiveTexture(GL_TEXTURE0);

    static const char *const *const FS[] = { &FS_TEX, &FS_LOGO, &FS_SHAPE, &FS_SHADOW, &FS_SHELF, &FS_DOWN, &FS_UP, &FS_GLASS, &FS_SHEEN };
    for (int i = 0; i < NPROGS; i++) {
        memset(ALL_PROGS[i], 0, sizeof *ALL_PROGS[i]);
        ALL_PROGS[i]->fs = *FS[i];
        ALL_PROGS[i]->n = i;
    }
    find_programs();
    if (!use(&R.tex)) { /* (no shader works here, then) */
        r_shutdown();
        return 0;
    }

    static const float unit[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    gl.GenBuffers(1, &R.quad);
    gl.BindBuffer(GL_ARRAY_BUFFER, R.quad);
    gl.BufferData(GL_ARRAY_BUFFER, sizeof unit, unit, GL_STATIC_DRAW);
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);

    static const unsigned char white[4] = { 255, 255, 255, 255 };
    R.white.id = new_texture(1, 1, white, GL_RGBA);
    R.white.w = R.white.h = 1;

    if (!make_targets()) {
        r_shutdown();
        return 0;
    }

    gl.Enable(GL_BLEND);
    gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    return 1;
}

void r_shutdown(void)
{
    if (R.ctx) {
        r_programs_settled();
        drop_saves();
        if (R.targets) drop_targets();
        if (R.white.id) {
            forget_tex(R.white.id);
            gl.DeleteTextures(1, &R.white.id);
            R.white.id = 0;
        }
        if (R.quad) {
            gl.DeleteBuffers(1, &R.quad);
            R.quad = 0;
        }
        for (int i = 0; i < NPROGS; i++) {
            if (ALL_PROGS[i]->id) gl.DeleteProgram(ALL_PROGS[i]->id);
            ALL_PROGS[i]->id = 0;
        }
        SDL_GL_DeleteContext(R.ctx);
    }
    R.ctx = NULL;
    R.cur = NULL;
}

void r_frame_begin(Uint8 r, Uint8 g, Uint8 b)
{
    SDL_GL_GetDrawableSize(R.win, &R.dw, &R.dh);
    bind_target(NULL);
    R.bare[0] = r / 255.0f, R.bare[1] = g / 255.0f, R.bare[2] = b / 255.0f;
    gl.ClearColor(R.bare[0], R.bare[1], R.bare[2], 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
}

void r_present(void) { SDL_GL_SwapWindow(R.win); }

void r_set_offset(float dx, float dy)
{
    R.orbit_x = dx;
    R.orbit_y = dy;
}

void r_translate(float dx, float dy)
{
    R.tx = dx;
    R.ty = dy;
}

void r_transform(float scale, float dx, float dy)
{
    R.scale = scale;
    R.dx = dx;
    R.dy = dy;
}

/* ------------------------------------------------------------------ textures */

static size_t tex_size(const Tex *t) { return (size_t)t->w * t->h * (t->alpha ? 1 : 4); }

/* (px NULL: its pixels come later, r_tex_part) */
static Tex *make_tex(const unsigned char *px, int w, int h, int alpha)
{
    if (w <= 0 || h <= 0) return NULL;
    Tex *t = malloc(sizeof *t);
    if (!t) return NULL;
    t->id = new_texture(w, h, px, alpha ? GL_ALPHA : GL_RGBA);
    t->w = w;
    t->h = h;
    t->serial = ++R.serial;
    t->alpha = alpha;
    t->shared = 0;
    R.tex_bytes += tex_size(t);
    R.textures++;
    return t;
}

Tex *r_tex(const unsigned char *rgba, int w, int h) { return rgba ? make_tex(rgba, w, h, 0) : NULL; }

Tex *r_tex_alpha(const unsigned char *alpha, int w, int h) { return alpha ? make_tex(alpha, w, h, 1) : NULL; }

#define PART_BYTES (1024 * 1024)

Tex *r_tex_part(Tex *t, const unsigned char *rgba, int w, int h, int *rows)
{
    if (!t && !(t = make_tex(NULL, w, h, 0))) {
        *rows = h;
        return NULL;
    }
    int n = PART_BYTES / (w * 4);
    if (n < 1) n = 1;
    if (n > h - *rows) n = h - *rows;
    bind_tex(0, t->id);
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, *rows, w, n, GL_RGBA, GL_UNSIGNED_BYTE, rgba + (size_t)*rows * w * 4);
    *rows += n;
    return t;
}

Tex *r_tex_share(Tex *t)
{
    if (t) t->shared++;
    return t;
}

void r_tex_free(Tex **t)
{
    if (!*t) return;
    if ((*t)->shared) { /* someone else still has it */
        (*t)->shared--;
        *t = NULL;
        return;
    }
    forget_tex((*t)->id);
    gl.DeleteTextures(1, &(*t)->id);
    R.tex_bytes -= tex_size(*t);
    R.textures--;
    free(*t);
    *t = NULL;
}

size_t r_texture_bytes(int *count)
{
    if (count) *count = R.textures;
    return R.tex_bytes;
}

size_t r_target_bytes(void)
{
    size_t n = 0;
    for (int i = 0; R.targets && i < NTARGETS; i++) n += (size_t)ALL_TARGETS[i]->w * ALL_TARGETS[i]->h * 4;
    return n;
}

size_t r_targets_release(void)
{
    size_t n = r_target_bytes();
    if (R.targets) drop_targets();
    return n;
}

/* ------------------------------------------------------------------ drawing */

/* what R.tex draws next is only an alpha, or a picture */
static void white(int on)
{
    if (R.tex.white_cur == on) return;
    gl.Uniform1f(R.tex.white, (float)on);
    R.tex.white_cur = on;
}

static void image_uv(const Tex *t, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
                     Uint8 r, Uint8 g, Uint8 b, Uint8 a, float radius)
{
    if (!t || !a || w <= 0 || h <= 0) return;
    if (noting(1, t, (float[]){ x, y, w, h, u0, v0, u1, v1, r, g, b, a, radius }, 13)) return;
    if (!use(&R.tex)) return;
    white(t->alpha);
    bind_tex(0, t->id);
    set_uv(&R.tex, u0, v0, u1, v1);
    gl.Uniform4f(R.tex.color, r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
    gl.Uniform1f(R.tex.radius, radius);
    quad(&R.tex, x, y, w, h);
}

void r_image(const Tex *t, float x, float y, float w, float h, Uint8 r, Uint8 g, Uint8 b, Uint8 a, float radius)
{
    image_uv(t, x, y, w, h, 0, 0, 1, 1, r, g, b, a, radius);
}

void r_image_part(const Tex *t, float x, float y, float w, float h, float u0, float u1, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    image_uv(t, x, y, w, h, u0, 0, u1, 1, r, g, b, a, 0);
}

void r_logo(const Tex *t, float x, float y, float w, float h, float radius, const LogoLook *l, Uint8 a)
{
    if (!t || !a || w <= 0 || h <= 0) return;
    if (noting(2, t, (float[]){ x, y, w, h, radius, l->mono, l->ref, l->span, l->faint, l->ink, l->r, l->g, l->b, a }, 14)) return;
    if (!use(&R.logo)) return;
    bind_tex(0, t->id);
    gl.Uniform4f(R.logo.color, l->r / 255.0f, l->g / 255.0f, l->b / 255.0f, l->mono ? 1 : l->ink);
    gl.Uniform4f(R.logo.mono, l->mono ? 1 : 0, l->ref, l->span > 0.02f ? 1 / l->span : 1, l->faint);
    gl.Uniform1f(R.logo.alpha, a / 255.0f);
    gl.Uniform1f(R.logo.radius, radius);
    quad(&R.logo, x, y, w, h);
}

/* the part of t (u0, v0, u1, v1) that covers w x h */
static void crop(const Tex *t, float w, float h, float uv[4])
{
    float s = fmaxf(w / t->w, h / t->h);
    float sw = w / s, sh = h / s;
    float x0 = (t->w - sw) / 2, y0 = (t->h - sh) / 4; /* bias upward, like the old cover crop */
    uv[0] = x0 / t->w, uv[1] = y0 / t->h, uv[2] = (x0 + sw) / t->w, uv[3] = (y0 + sh) / t->h;
}

static void cover(const Tex *t, float x, float y, float w, float h, Uint8 shade, Uint8 a, float radius)
{
    if (!t) return;
    float uv[4];
    crop(t, w, h, uv);
    image_uv(t, x, y, w, h, uv[0], uv[1], uv[2], uv[3], shade, shade, shade, a, radius);
}

void r_cover(const Tex *t, float x, float y, float w, float h, Uint8 a, float radius)
{
    cover(t, x, y, w, h, 255, a, radius);
}

void r_cover_shaded(const Tex *t, float x, float y, float w, float h, Uint8 shade, Uint8 a)
{
    cover(t, x, y, w, h, shade, a, 0);
}

void r_shelf(const Tex *t, Uint8 r, Uint8 g, Uint8 b, Uint8 a, int first, float scrims)
{
    if (!a && !first) return;
    if (noting(5, t, (float[]){ r, g, b, a, first, scrims }, 6)) return;
    if (!use(&R.shelf)) return;
    float uv[4] = { 0, 0, 1, 1 };
    if (t) crop(t, (float)R.lw, (float)R.lh, uv);
    bind_tex(0, t ? t->id : R.white.id);
    set_uv(&R.shelf, uv[0], uv[1], uv[2], uv[3]);
    gl.Uniform4f(R.shelf.color, r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
    gl.Uniform4f(R.shelf.under, R.bare[0], R.bare[1], R.bare[2], first ? 1 : 0);
    gl.Uniform1f(R.shelf.alpha, scrims);
    if (first) gl.Disable(GL_BLEND);
    quad(&R.shelf, 0, 0, (float)R.lw, (float)R.lh);
    if (first) gl.Enable(GL_BLEND);
}

void r_shape(float x, float y, float w, float h, float radius, Uint8 r, Uint8 g, Uint8 b, Uint8 a,
             float stroke, float top_a, float bottom_a)
{
    if (!a || w <= 0 || h <= 0) return;
    if (noting(3, NULL, (float[]){ x, y, w, h, radius, r, g, b, a, stroke, top_a, bottom_a }, 12)) return;
    if (!use(&R.shape)) return;
    gl.Uniform4f(R.shape.color, r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
    gl.Uniform1f(R.shape.radius, fminf(radius, fminf(w, h) / 2));
    gl.Uniform1f(R.shape.stroke, stroke);
    gl.Uniform2f(R.shape.grad, top_a, bottom_a);
    quad(&R.shape, x, y, w, h);
}

static void shadow(float x, float y, float w, float h, float radius, float blur, float dy, float alpha, int under)
{
    if (alpha <= 0 || w <= 0 || h <= 0) return;
    if (noting(4, NULL, (float[]){ x, y, w, h, radius, blur, dy, alpha, under }, 9)) return;
    if (!use(&R.shadow)) return;
    radius = fminf(radius, fminf(w, h) / 2);
    gl.Uniform4f(R.shadow.color, 0, 0, 0, alpha);
    gl.Uniform4f(R.shadow.shape, x, y + dy, w, h);
    gl.Uniform1f(R.shadow.radius, radius);
    gl.Uniform1f(R.shadow.blur, blur);
    float qx = x - blur * 1.5f, qy = y + dy - blur * 1.5f, qw = w + blur * 3, qh = h + blur * 3;
    /* what the shape covers: inside its corners' arcs (0.3 r in), on whole pixels, so the four bands
     * around it meet exactly (no seam, no pixel drawn twice) */
    float in = radius * 0.3f + 1, hx0 = ceilf(x + in), hy0 = ceilf(y + in), hx1 = floorf(x + w - in), hy1 = floorf(y + h - in);
    if (!under || hx1 - hx0 < 8 || hy1 - hy0 < 8 || hy0 < qy || hy1 > qy + qh) {
        quad(&R.shadow, qx, qy, qw, qh);
        return;
    }
    float x0 = floorf(qx), y0 = floorf(qy), x1 = ceilf(qx + qw), y1 = ceilf(qy + qh);
    quad(&R.shadow, x0, y0, x1 - x0, hy0 - y0);   /* above it, */
    quad(&R.shadow, x0, hy1, x1 - x0, y1 - hy1);  /* below, */
    quad(&R.shadow, x0, hy0, hx0 - x0, hy1 - hy0); /* and either side */
    quad(&R.shadow, hx1, hy0, x1 - hx1, hy1 - hy0);
}

void r_shadow(float x, float y, float w, float h, float radius, float blur, float dy, float alpha)
{
    shadow(x, y, w, h, radius, blur, dy, alpha, 0);
}

void r_shadow_under(float x, float y, float w, float h, float radius, float blur, float dy, float alpha)
{
    shadow(x, y, w, h, radius, blur, dy, alpha, 1);
}

void r_fill(Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    /* past the edges by more than the pixel orbit moves things: shifted with everything else, an
     * exact fill left a strip at one edge where the next row of tiles showed through the black */
    r_shape(-16, -16, (float)R.lw + 32, (float)R.lh + 32, 0, r, g, b, a, 0, 1, 1);
}

/* ------------------------------------------------------------------ backdrop + glass */

void r_backdrop_note(void)
{
    H.on = 1;
    H.h = 1469598103934665603ULL;
}

int r_backdrop_unchanged(int which)
{
    H.on = 0;
    if (R.held[which] && R.print[which] == H.h) return 1;
    R.print[which] = H.h;
    R.held[which] = 1;
    return 0;
}

unsigned r_backdrops_drawn(int which) { return R.drawn[which]; }

void r_backdrop_begin(int which)
{
    if (!R.targets && !make_targets()) { /* (let go while hidden: made again for the first frame back) */
        R.drawing = -1;
        return;
    }
    R.drawing = which;
    R.drawn[which]++;
    bind_target(&R.backdrop[which]);
    R.bare[0] = R.bare[1] = R.bare[2] = 0;
    gl.ClearColor(0, 0, 0, 1);
    gl.Clear(GL_COLOR_BUFFER_BIT);
}

void r_use_backdrop(int which) { R.used = which; }

/* one full-target blur pass; FBO textures are bottom-up, hence the flipped v. The clear first tells a
 * tiled GPU (the C3's Mali) it needn't load what the target held: the pass covers all of it. */
static void blur_pass(Prog *p, const Target *src, const Target *dst)
{
    bind_target(dst);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    if (!use(p)) return;
    bind_tex(0, src->tex);
    gl.Uniform2f(p->halfpix, 0.5f / src->w, 0.5f / src->h);
    set_uv(p, 0, 1, 1, 0);
    quad(p, 0, 0, (float)R.lw, (float)R.lh);
}

void r_backdrop_end(void)
{
    if (!R.targets || R.drawing < 0) return;
    gl.Disable(GL_BLEND);
    blur_pass(&R.down, &R.backdrop[R.drawing], &R.d1);
    blur_pass(&R.down, &R.d1, &R.d2);
    blur_pass(&R.down, &R.d2, &R.d3);
    blur_pass(&R.up, &R.d3, &R.u2);
    blur_pass(&R.up, &R.u2, &R.soft[R.drawing]);
    gl.Enable(GL_BLEND);
    bind_target(NULL);
}

void r_backdrop_image(int blurred, Uint8 alpha, Uint8 dim)
{
    if (!alpha) return;
    if (noting(6, NULL, (float[]){ blurred, alpha, dim, R.used }, 4)) return;
    if (!R.targets) return;
    const Target *t = blurred ? &R.soft[R.used] : &R.backdrop[R.used];
    float k = alpha == 255 ? 1 - dim / 255.0f : 1; /* over nothing: dimmed as it's drawn, no fill over the screen */
    if (!use(&R.tex)) return;
    white(0);
    bind_tex(0, t->tex);
    set_uv(&R.tex, 0, 1, 1, 0); /* FBO textures are bottom-up */
    gl.Uniform4f(R.tex.color, k, k, k, alpha / 255.0f);
    gl.Uniform1f(R.tex.radius, 0);
    quad(&R.tex, 0, 0, (float)R.lw, (float)R.lh);
    if (alpha < 255 && dim) r_fill(0, 0, 0, dim);
}

void r_glass(const Glass *g)
{
    if (g->alpha <= 0 || g->w <= 0 || g->h <= 0) return;
    if (noting(7, NULL, (float[]){ g->x, g->y, g->w, g->h, g->radius, g->legible, g->lens, g->light_x, g->light_y, g->focus,
                                   g->alpha, g->tr, g->tg, g->tb, g->ta, g->blurred, g->dimmed, R.used }, 18))
        return;
    if (!R.targets) return;
    if (!use(&R.glass)) return;
    bind_tex(1, R.soft[R.used].tex);
    bind_tex(0, R.backdrop[R.used].tex);
    float lx = g->light_x, ly = g->light_y, ll = sqrtf(lx * lx + ly * ly);
    if (ll < 0.001f) { lx = -0.6f; ly = -0.8f; ll = 1; }
    gl.Uniform1f(R.glass.radius, fminf(g->radius, fminf(g->w, g->h) / 2));
    gl.Uniform1f(R.glass.lens, g->lens);
    gl.Uniform1f(R.glass.legible, g->legible);
    gl.Uniform2f(R.glass.light, lx / ll, ly / ll);
    gl.Uniform1f(R.glass.focus, g->focus);
    gl.Uniform4f(R.glass.tint, g->tr / 255.0f, g->tg / 255.0f, g->tb / 255.0f, g->ta / 255.0f);
    gl.Uniform1f(R.glass.alpha, g->alpha);
    gl.Uniform2f(R.glass.behind, g->blurred, 1 - g->dimmed);
    quad(&R.glass, g->x, g->y, g->w, g->h);
}

/* ------------------------------------------------------------------ GPU timing */

/* GL_EXT_disjoint_timer_query: a few frames' queries in flight, read back in order */
enum { GPU_Q = 4 };
static struct {
    void (GL_APIENTRYP gen)(GLsizei, GLuint *);
    void (GL_APIENTRYP begin)(GLenum, GLuint);
    void (GL_APIENTRYP end)(GLenum);
    void (GL_APIENTRYP get)(GLuint, GLenum, GLuint *);
    void (GL_APIENTRYP get64)(GLuint, GLenum, khronos_uint64_t *);
    void (GL_APIENTRYP bits)(GLenum, GLenum, GLint *);
    GLuint q[GPU_Q];
    unsigned begun, read;
    int tried, ok, active;
} T;

int r_gpu_timer(void)
{
    if (T.tried) return T.ok;
    T.tried = 1;
    const char *ext = (const char *)gl.GetString(GL_EXTENSIONS);
    if (!ext || !strstr(ext, "GL_EXT_disjoint_timer_query")) return 0;
    T.gen = SDL_GL_GetProcAddress("glGenQueriesEXT");
    T.begin = SDL_GL_GetProcAddress("glBeginQueryEXT");
    T.end = SDL_GL_GetProcAddress("glEndQueryEXT");
    T.get = SDL_GL_GetProcAddress("glGetQueryObjectuivEXT");
    T.get64 = SDL_GL_GetProcAddress("glGetQueryObjectui64vEXT");
    T.bits = SDL_GL_GetProcAddress("glGetQueryivEXT");
    if (!T.gen || !T.begin || !T.end || !T.get || !T.get64 || !T.bits) return 0;
    GLint bits = 0;
    T.bits(GL_TIME_ELAPSED_EXT, GL_QUERY_COUNTER_BITS_EXT, &bits); /* 0: it has the extension but can't time */
    if (bits <= 0) return 0;
    T.gen(GPU_Q, T.q);
    return T.ok = 1;
}

void r_finish(void) { gl.Finish(); }

const char *r_gl_info(int what)
{
    if (what < 2) return (const char *)gl.GetString(what ? GL_VERSION : GL_RENDERER);
    static char can[80];
    const char *ext = (const char *)gl.GetString(GL_EXTENSIONS);
    GLint formats = 0;
    gl.GetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS_OES, &formats);
    snprintf(can, sizeof can, "shader programs %s be kept, compiled %s", formats > 0 ? "can" : "can't",
             ext && strstr(ext, "parallel_shader_compile") ? "side by side" : "one by one");
    return can;
}

void r_gpu_begin(void)
{
    if (!T.ok || T.active || T.begun - T.read >= GPU_Q) return; /* all of them still on the GPU: this frame goes untimed */
    T.begin(GL_TIME_ELAPSED_EXT, T.q[T.begun % GPU_Q]);
    T.active = 1;
}

void r_gpu_end(void)
{
    if (!T.active) return;
    T.end(GL_TIME_ELAPSED_EXT);
    T.begun++;
    T.active = 0;
}

long r_gpu_result(int wait)
{
    if (T.read == T.begun) return -1;
    GLuint q = T.q[T.read % GPU_Q], in = 0;
    if (!wait && (T.get(q, GL_QUERY_RESULT_AVAILABLE_EXT, &in), !in)) return -1;
    khronos_uint64_t ns = 0;
    T.get64(q, GL_QUERY_RESULT_EXT, &ns);
    T.read++;
    GLint disjoint = 0;
    gl.GetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    return disjoint ? -2 : (long)(ns / 1000);
}

void r_sheen(float x, float y, float w, float h, float radius, float light_x, float light_y, float focus)
{
    if (focus <= 0.004f || w <= 0 || h <= 0) return;
    if (noting(8, NULL, (float[]){ x, y, w, h, radius, light_x, light_y, focus }, 8)) return;
    float ll = sqrtf(light_x * light_x + light_y * light_y);
    if (ll < 0.001f) { light_x = -0.6f; light_y = -0.8f; ll = 1; }
    if (!use(&R.sheen)) return;
    gl.Uniform1f(R.sheen.radius, fminf(radius, fminf(w, h) / 2));
    gl.Uniform2f(R.sheen.light, light_x / ll, light_y / ll);
    gl.Uniform1f(R.sheen.focus, focus);
    gl.BlendFuncSeparate(GL_ONE, GL_SRC_ALPHA, GL_ZERO, GL_ONE);
    quad(&R.sheen, x, y, w, h);
    gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

int r_read_pixels(unsigned char *buf, int *w, int *h)
{
    *w = R.dw;
    *h = R.dh;
    if (!buf) return 0;
    bind_target(NULL);
    gl.ReadPixels(0, 0, R.dw, R.dh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    size_t row = (size_t)R.dw * 4;
    unsigned char *tmp = malloc(row);
    if (!tmp) return 0;
    for (int y = 0; y < R.dh / 2; y++) { /* GL rows are bottom-up */
        memcpy(tmp, buf + y * row, row);
        memcpy(buf + y * row, buf + (R.dh - 1 - y) * row, row);
        memcpy(buf + (R.dh - 1 - y) * row, tmp, row);
    }
    free(tmp);
    return 1;
}
