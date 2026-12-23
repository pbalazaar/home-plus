/* Home+'s service: its start-ups, kept across restarts of the TV (a restart empties /tmp, where the service logs): a
 * line when the boot script starts, one when it's done (init.d/50-homeplus writes those), and one when the service
 * starts. So a start-up whose boot script Homebrew Channel skipped (its failsafe mode: the one after a start-up that
 * didn't finish) can be told apart afterwards. */
#ifndef HOMEPLUS_SVC_BOOT_HISTORY_H
#define HOMEPLUS_SVC_BOOT_HISTORY_H

#include <stdint.h>

#include "loop.h"

typedef struct BootHistory BootHistory;

typedef struct {
    Loop *loop;
    const char *file;         /* e.g. /var/lib/webosbrew/homeplus-boots.log */
    const char *script_file;  /* the boot script itself, in Home+'s package: an install or update writes it */
    const char *script_mark;  /* what it leaves in /tmp. NULL -> HOMEPLUS_BOOT_SCRIPT_MARK or /tmp/homeplus-boot-script */
    const char *boot_id_file; /* NULL -> HOMEPLUS_BOOT_ID_FILE or /proc/sys/kernel/random/boot_id */
    const char *uptime_file;  /* NULL -> HOMEPLUS_UPTIME_FILE or /proc/uptime */
    int keep;                 /* lines (0: 400, three a start-up, so months of them) */
    int grace_s;              /* Homebrew Channel has run init.d by then (0: 180; the C3 has by ~50) */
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
/* Whether the boot script started in this start-up of the TV: 1 or 0, or -1 when that can't be told (no line of the boot
 * script's yet, or Home+ installed or updated since the start-up began). By its mark in /tmp, which a restart empties: the
 * boot id in the lines is the same in every start-up of a TV that starts from a saved image, as the C3 does. */
int boot_history_script_ran(const BootHistory *bh);
/* Seconds since the TV started, or -1 when that can't be told */
int64_t boot_history_uptime(const BootHistory *bh);
void boot_history_start(BootHistory *bh, const char *version);

#endif /* HOMEPLUS_SVC_BOOT_HISTORY_H */
