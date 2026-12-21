/* Home+ native service: persistent start-up history (service/boot-history.js parity). */
#ifndef HOMEPLUS_SVC_BOOT_HISTORY_H
#define HOMEPLUS_SVC_BOOT_HISTORY_H

#include <stdint.h>

#include "loop.h"

typedef struct BootHistory BootHistory;

typedef struct {
    Loop *loop;
    const char *file;         /* e.g. /var/lib/webosbrew/homeplus-boots.log */
    const char *script_file;  /* package's init.d/50-homeplus (ctime checks install-this-boot) */
    const char *boot_id_file; /* NULL -> HOMEPLUS_BOOT_ID_FILE or /proc/sys/kernel/random/boot_id */
    const char *uptime_file;  /* NULL -> HOMEPLUS_UPTIME_FILE or /proc/uptime */
    int keep;                 /* 0 -> default 400 lines */
    int grace_s;              /* 0 -> default 180 seconds */
    /* Optional test seams (NULL -> production defaults) */
    int64_t (*now_ms)(void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    int (*write_fn)(const char *file, const char *text, void *ctx);
    void *ctx;
} BootHistoryOpts;

BootHistory *boot_history_new(const BootHistoryOpts *opts);
void boot_history_free(BootHistory *bh);

const char *boot_history_file(const BootHistory *bh);
void boot_history_note(BootHistory *bh, const char *what);
/* Returns 1 (true: ran this boot), 0 (false: skipped/failsafe), or -1 (unknown/null). */
int boot_history_script_ran(const BootHistory *bh);
void boot_history_start(BootHistory *bh, const char *version);

#endif /* HOMEPLUS_SVC_BOOT_HISTORY_H */
