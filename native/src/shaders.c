/* Home+ native: the shader programs' compiled form goes to the service, which keeps it for the next start (programs.h).
 * One of chore()'s, as saving it can wait until nothing moves. */
#include "home.h"
#include "render.h"

/* 0: there's nothing to save */
int shaders_save(void)
{
    unsigned char *file;
    size_t len;
    if (!r_programs_file(&file, &len)) return 0;
    if (file) {
        log_remote("native: the shader programs are kept for the next start (%u KB)", (unsigned)(len / 1024));
        net_post_data("/api/shaders", file, len);
    }
    return 1;
}
