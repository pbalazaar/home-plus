/* Home+ native: the shader programs kept for the next start (programs.c), and render.c making its programs with them, on a
 * stand-in for the TV's driver that counts what it's asked. A start with no file compiles them all and saves them; the next
 * compiles none; and whatever is wrong with the file (another driver's, cut short, a byte changed, refused by the driver, a
 * start that ended while they were tried), every program is there all the same, compiled.
 * `make -C native test` builds and runs it (tools/test.sh native). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/render.c"

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

/* ------------------------------------------------------------------ the stand-in driver */

static struct {
    const char *version, *extensions;
    int formats, refuse;      /* refuse: it takes no program back */
    int compiled, loaded, got; /* what it was asked */
    unsigned ids;
    unsigned char linked[4096];
} D;

#define BINARY 5000 /* bytes of a program, all its own number, and FORMAT its format */
#define FORMAT 0x8F61

static GLuint GL_APIENTRY d_create(void) { return ++D.ids; }
static GLuint GL_APIENTRY d_shader(GLenum kind) { return ++D.ids; }
static void GL_APIENTRY d_gen(GLsizei n, GLuint *ids) { while (n--) *ids++ = ++D.ids; }
static void GL_APIENTRY d_compile(GLuint s) { D.compiled++; }
static void GL_APIENTRY d_shaderiv(GLuint s, GLenum what, GLint *v) { *v = 1; }
static void GL_APIENTRY d_link(GLuint p) { D.linked[p] = 1; }
static GLenum GL_APIENTRY d_complete(GLenum t) { return GL_FRAMEBUFFER_COMPLETE; }
static GLint GL_APIENTRY d_uniform(GLuint p, const char *name) { return 0; }

static void GL_APIENTRY d_programiv(GLuint p, GLenum what, GLint *v)
{
    *v = what == GL_PROGRAM_BINARY_LENGTH_OES ? BINARY : D.linked[p];
}

static void GL_APIENTRY d_integer(GLenum what, GLint *v) { *v = what == GL_NUM_PROGRAM_BINARY_FORMATS_OES ? D.formats : 0; }

static const GLubyte *GL_APIENTRY d_string(GLenum what)
{
    return (const GLubyte *)(what == GL_EXTENSIONS ? D.extensions : what == GL_VERSION ? D.version : "stand-in");
}

static void GL_APIENTRY d_get(GLuint p, GLsizei cap, GLsizei *len, GLenum *format, void *out)
{
    D.got++;
    memset(out, (int)(p & 255), BINARY);
    *len = BINARY;
    *format = FORMAT;
}

static void GL_APIENTRY d_load(GLuint p, GLenum format, const void *data, GLint len)
{
    D.loaded++;
    const unsigned char *b = data;
    int whole = len == BINARY && format == FORMAT;
    for (int i = 1; i < len; i++) whole &= b[i] == b[0];
    CHECK(whole, "the driver was handed something it never gave out");
    D.linked[p] = whole && !D.refuse;
}

/* (each of the rest is called as what it is, and does nothing) */
static void GL_APIENTRY d_none(void) { }

void *SDL_GL_GetProcAddress(const char *name)
{
    static const struct { const char *name; void *fn; } ALL[] = {
        { "glCreateProgram", d_create }, { "glCreateShader", d_shader }, { "glCompileShader", d_compile },
        { "glGetShaderiv", d_shaderiv }, { "glLinkProgram", d_link }, { "glGetProgramiv", d_programiv },
        { "glGetIntegerv", d_integer }, { "glGetString", d_string }, { "glGenTextures", d_gen }, { "glGenBuffers", d_gen },
        { "glGenFramebuffers", d_gen }, { "glCheckFramebufferStatus", d_complete }, { "glGetUniformLocation", d_uniform },
        { "glGetProgramBinaryOES", d_get }, { "glProgramBinaryOES", d_load },
        { "glGetProgramBinary", d_get }, { "glProgramBinary", d_load },
    };
    for (size_t i = 0; i < sizeof ALL / sizeof *ALL; i++)
        if (!strcmp(ALL[i].name, name)) return ALL[i].fn;
    return d_none;
}

SDL_GLContext SDL_GL_CreateContext(SDL_Window *w) { return &D; }
int SDL_GL_MakeCurrent(SDL_Window *w, SDL_GLContext c) { return 0; }
int SDL_GL_SetSwapInterval(int i) { return 0; }
void SDL_GL_GetDrawableSize(SDL_Window *w, int *x, int *y) { *x = 1920, *y = 1080; }
void SDL_GL_DeleteContext(SDL_GLContext c) { }
const char *SDL_GetError(void) { return ""; }

/* ------------------------------------------------------------------ starts of Home+ */

static char file[256], mark[300];

static int there(const char *path) { return access(path, F_OK) == 0; }

/* One start: every program made, then what there is to save put in the file, as the service does. crash: it ends before
 * that. Returns whether something was saved. */
static int start(int crash)
{
    D.compiled = D.loaded = D.got = 0;
    memset(D.linked, 0, sizeof D.linked);
    D.ids = 0;
    memset(&R, 0, sizeof R);
    CHECK(r_init(NULL, 1920, 1080), "it didn't start");
    for (int i = 0; i < NPROGS; i++) CHECK(use(ALL_PROGS[i]), "program %d isn't there", i);
    double ms;
    int loaded, n = r_programs(&ms, &loaded);
    CHECK(n == NPROGS && loaded == NPROGS - D.compiled / 2, "%d programs, %d of them said to be from the file, %d compiled", n, loaded, D.compiled / 2);
    if (crash) return 0;

    int saved = 0, steps = 0;
    unsigned char *b;
    size_t len;
    while (r_programs_file(&b, &len)) {
        CHECK(++steps <= NPROGS + 1, "saving never ends");
        if (steps > NPROGS + 1) break;
        if (!b) continue;
        FILE *f = fopen(file, "wb");
        fwrite(b, 1, len, f);
        fclose(f);
        free(b);
        saved = 1;
    }
    CHECK(!there(mark), "the mark is left after a start that went well");
    r_shutdown();
    return saved;
}

static void expect(const char *what, int saved, int compiled, int loaded, int saves)
{
    CHECK(D.compiled == compiled * 2 && D.loaded == loaded && saved == saves,
          "%s: %d compiled, %d tried from the file, saved: %d (expected %d, %d, %d)", what, D.compiled / 2, D.loaded, saved, compiled, loaded, saves);
}

static unsigned char *slurp(size_t *len)
{
    static unsigned char b[PROGRAMS_MAX];
    FILE *f = fopen(file, "rb");
    *len = f ? fread(b, 1, sizeof b, f) : 0;
    if (f) fclose(f);
    return b;
}

static void spit(const unsigned char *b, size_t len)
{
    FILE *f = fopen(file, "wb");
    fwrite(b, 1, len, f);
    fclose(f);
}

static void fresh(void)
{
    unlink(file);
    unlink(mark);
    D.version = "OpenGL ES 3.2 v1.r46p0";
    D.extensions = "GL_OES_rgb8_rgba8 GL_OES_get_program_binary";
    D.formats = 1;
    D.refuse = 0;
}

int main(void)
{
    snprintf(file, sizeof file, "/tmp/homeplus-programs-test-%d", (int)getpid());
    snprintf(mark, sizeof mark, "%s.trying", file);
    setenv("HOMEPLUS_SHADERS_FILE", file, 1);

    /* the first start, and the next */
    fresh();
    expect("no file", start(0), NPROGS, 0, 1);
    expect("the next start", start(0), 0, NPROGS, 0);
    CHECK(D.got == 0, "a start with nothing to save asked for the programs again");

    /* the core functions of OpenGL ES 3, where the extension isn't named */
    fresh();
    D.extensions = "";
    expect("ES 3, no file", start(0), NPROGS, 0, 1);
    expect("ES 3, the next start", start(0), 0, NPROGS, 0);

    /* a driver that can't: as before there was a file */
    fresh();
    D.formats = 0;
    expect("no format", start(0), NPROGS, 0, 0);
    fresh();
    D.extensions = "", D.version = "OpenGL ES 2.0";
    expect("ES 2 without the extension", start(0), NPROGS, 0, 0);

    /* another driver: its own programs take the others' place */
    fresh();
    start(0);
    D.version = "OpenGL ES 3.2 v1.r47p0";
    expect("another driver", start(0), NPROGS, 0, 1);
    expect("another driver, the next start", start(0), 0, NPROGS, 0);

    /* a file that isn't as it was written: never handed to the driver */
    fresh();
    start(0);
    size_t len;
    unsigned char *b = slurp(&len);
    CHECK(len > (size_t)NPROGS * BINARY && len < (size_t)NPROGS * BINARY + 400, "the file is %zu bytes", len);
    unsigned char *good = malloc(len);
    memcpy(good, b, len);
    for (size_t at = 0; at < len; at += at < 200 ? 1 : 997) {
        memcpy(b, good, len);
        b[at] ^= 0x80;
        spit(b, len);
        expect("a byte changed", start(0), NPROGS, 0, 1);
    }
    static const size_t CUT[] = { 0, 1, 39, 40, 100, 6000 };
    for (size_t i = 0; i < sizeof CUT / sizeof *CUT; i++) {
        spit(good, CUT[i]);
        expect("cut short", start(0), NPROGS, 0, 1);
    }
    spit(good, len - 1);
    expect("its last byte missing", start(0), NPROGS, 0, 1);
    memcpy(b, good, len);
    b[len] = 0;
    spit(b, len + 1);
    expect("a byte too many", start(0), NPROGS, 0, 1);

    /* a driver that refuses what it gave out: asked once a start, and no more after three */
    fresh();
    start(0);
    D.refuse = 1;
    for (int i = 0; i < PROGRAMS_TRIES; i++) expect("refused", start(0), NPROGS, 1, 1);
    expect("given up", start(0), NPROGS, 0, 0);
    slurp(&len);
    CHECK(len < 400, "the file that says so is %zu bytes", len);
    D.refuse = 0, D.version = "OpenGL ES 3.2 v1.r47p0"; /* (until the driver is another) */
    expect("given up, then another driver", start(0), NPROGS, 0, 1);

    /* starts that end while the programs are tried: the one after compiles them, and it stops after three */
    fresh();
    start(0);
    for (int i = 0; i < PROGRAMS_TRIES; i++) {
        start(1);
        CHECK(there(mark), "no mark is left by a start that ended early");
        expect("after a start that ended early", start(0), NPROGS, 0, 1);
    }
    expect("given up after those", start(0), NPROGS, 0, 0);

    /* one that ends early where nothing was tried says nothing */
    fresh();
    start(1);
    CHECK(!there(mark), "a mark with nothing to try");
    /* hidden before it had them all: that start is over, as far as the programs go */
    start(0);
    start(1);
    r_programs_settled();
    CHECK(!there(mark), "the mark is left once Home+ is hidden");
    expect("the start after it", start(0), 0, NPROGS, 0);

    /* more than there's room for isn't put together */
    static unsigned char big[PROGRAMS_MAX];
    SavedProgram two[2] = { { 1, PROGRAMS_MAX / 2, big }, { 1, PROGRAMS_MAX / 2, big } };
    CHECK(!programs_pack(two, 2, &len), "a file over its limit");

    free(good);
    unlink(file);
    unlink(mark);
    printf(failures ? "programs: %d FAILED\n" : "programs: ok\n", failures);
    return failures != 0;
}
