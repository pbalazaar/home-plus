/* Home+ native: JPEGs through the TV's libjpeg-turbo. See jpeg.h. */
#include "jpeg.h"

#include <dlfcn.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#include <libjpeg/jpeglib.h>

/* The library's functions, looked up when the first picture comes. Every firmware from webOS 4.0 on that webOSbrew
 * has the files' names of has them, but Home+ isn't linked to the library, so that it also starts on a TV without it. */
static struct {
    int ok; /* they're all there */
    __typeof__(jpeg_std_error) *std_error;
    __typeof__(jpeg_CreateDecompress) *create;
    __typeof__(jpeg_mem_src) *mem_src;
    __typeof__(jpeg_read_header) *read_header;
    __typeof__(jpeg_has_multiple_scans) *has_multiple_scans;
    __typeof__(jpeg_calc_output_dimensions) *calc_output_dimensions;
    __typeof__(jpeg_start_decompress) *start;
    __typeof__(jpeg_read_scanlines) *read_scanlines;
    __typeof__(jpeg_destroy_decompress) *destroy;
} L;

static void load(void)
{
    const struct { void *at; const char *name; } all[] = {
        { &L.std_error, "jpeg_std_error" }, { &L.create, "jpeg_CreateDecompress" }, { &L.mem_src, "jpeg_mem_src" },
        { &L.read_header, "jpeg_read_header" }, { &L.has_multiple_scans, "jpeg_has_multiple_scans" },
        { &L.calc_output_dimensions, "jpeg_calc_output_dimensions" }, { &L.start, "jpeg_start_decompress" },
        { &L.read_scanlines, "jpeg_read_scanlines" }, { &L.destroy, "jpeg_destroy_decompress" },
    };
    const char *name = getenv("HOMEPLUS_LIBJPEG"); /* (tests: one that isn't there) */
    void *lib = dlopen(name ? name : "libjpeg.so.62", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return;
    for (size_t i = 0; i < sizeof all / sizeof *all; i++)
        if (!(*(void **)all[i].at = dlsym(lib, all[i].name))) return;
    L.ok = 1;
}

/* A JPEG being read (on the heap: it outlives each call, and an error's way out of one). */
typedef struct {
    Jpeg pub; /* what net.c sees of it: first */
    struct jpeg_decompress_struct c;
    struct jpeg_error_mgr err;
    jmp_buf failed; /* where an error in the library comes out: in the function here that called it */
    int started;
} Reader;

/* By itself the library ends the program on an error. A warning is one here too: it goes on from there with
 * grey for what's missing of a file cut short or broken, and what becomes of such a file is stb_image's to say. */
static void on_error(j_common_ptr c)
{
    longjmp(((Reader *)c->client_data)->failed, 1);
}

static void on_message(j_common_ptr c, int level)
{
    if (level < 0) on_error(c);
}

static void no_output(j_common_ptr c)
{
}

/* Is it one for the library: brightness and colours, or brightness alone? stb_image keeps the odd ones, which it
 * reads its own way: four colours (print), and red, green and blue stored as such. It knows those by their names
 * too, where the library goes by the file's header alone. */
static int usual(const struct jpeg_decompress_struct *c)
{
    const jpeg_component_info *p = c->comp_info;
    if (c->jpeg_color_space == JCS_GRAYSCALE) return 1;
    return c->jpeg_color_space == JCS_YCbCr && !(p[0].component_id == 'R' && p[1].component_id == 'G' && p[2].component_id == 'B');
}

/* It can make each block of 8 x 8 pixels n x n: the fewest eighths that give w x h at least. 0: not even all do. */
static int sized(struct jpeg_decompress_struct *c, int w, int h)
{
    c->scale_denom = 8;
    for (c->scale_num = 1; c->scale_num <= 8; c->scale_num++) {
        L.calc_output_dimensions(c);
        if ((int)c->output_width >= w && (int)c->output_height >= h) return 1;
    }
    return 0;
}

Jpeg *jpeg_open(const unsigned char *data, size_t len, int w, int h)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (len < 2 || data[0] != 0xff || data[1] != 0xd8) return NULL;
    pthread_once(&once, load);
    Reader *r = L.ok ? calloc(1, sizeof *r) : NULL;
    if (!r) return NULL;
    struct jpeg_decompress_struct *c = &r->c;
    c->err = L.std_error(&r->err);
    r->err.error_exit = on_error;
    r->err.emit_message = on_message;
    r->err.output_message = no_output;
    c->client_data = r;
    if (setjmp(r->failed)) {
        jpeg_close(&r->pub);
        return NULL;
    }
    L.create(c, JPEG_LIB_VERSION, sizeof *c);
    L.mem_src(c, data, len);
    L.read_header(c, TRUE);
    c->out_color_space = JCS_EXT_RGBA;
    if (!usual(c) || !sized(c, w, h)) {
        jpeg_close(&r->pub);
        return NULL;
    }
    r->pub.w = (int)c->output_width;
    r->pub.h = (int)c->output_height;
    /* one that comes in several scans (progressive) is put together in memory first, all its coefficients */
    for (int i = 0; L.has_multiple_scans(c) && i < c->num_components; i++)
        r->pub.holds += (size_t)c->comp_info[i].width_in_blocks * c->comp_info[i].height_in_blocks * sizeof(JBLOCK);
    return &r->pub;
}

int jpeg_row(Jpeg *j, unsigned char *rgba)
{
    Reader *r = (Reader *)j;
    if (setjmp(r->failed)) return 0;
    if (!r->started) {
        L.start(&r->c);
        r->started = 1;
    }
    return L.read_scanlines(&r->c, &rgba, 1) == 1;
}

void jpeg_close(Jpeg *j)
{
    if (!j) return;
    L.destroy(&((Reader *)j)->c);
    free(j);
}
