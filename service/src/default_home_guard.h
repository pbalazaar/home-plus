/* Home+ native service: independent Default Home recovery guard (service/default-home-guard.js parity).
 * Compiled into the same native binary (invoked via "--default-home-guard --start|--watch|--restore <state.json>")
 * and copied durably to <stateDir>/guard so it survives app removal with zero Node.js dependency. */
#ifndef HOMEPLUS_SVC_DEFAULT_HOME_GUARD_H
#define HOMEPLUS_SVC_DEFAULT_HOME_GUARD_H

#include <stddef.h>
#include <sys/types.h>

#include "cJSON.h"

#define DHG_APP_ID "com.github.pbalazaar.homeplus"

/* Validates an app id matching /^[a-zA-Z0-9._-]+$/. */
int dhg_valid_id(const char *s);
/* Validates defaultApps object: "home" absent, null, or valid app id. */
int dhg_valid_home_obj(const cJSON *apps);
/* Compares the "home" property of two defaultApps objects (distinguishing absent vs null vs string). */
int dhg_home_val_eq(const cJSON *a, const cJSON *b);

/* Loads and validates state.json v1 schema. Returns NULL on error (sets *out_errno if non-NULL). */
cJSON *dhg_load(const char *file, int *out_errno);
/* Durable atomic JSON write (0600, O_EXCL temp, fsync file, rename, fsync parent dir). */
int dhg_atomic(const char *file, const cJSON *value);
/* Durable copy of the currently running executable to dst_path (mode 0755). */
int dhg_copy_self_durable(const char *dst_path);
/* Restores Home+ config.json fields saved in state.previous without losing unrelated keys. */
int dhg_restore_config(const cJSON *state, char *err, size_t errcap);
/* Syncs directory metadata to disk (Linux). */
void dhg_sync_dir(const char *dir);

/* Spawns detached "<helper_bin> --default-home-guard <mode> <state_file>", closing all FDs > 2
 * directly in C (no shell), redirecting stdin to /dev/null and stdout/stderr to <state_file>.log. */
pid_t dhg_spawn(const char *helper_bin, const char *mode, const char *state_file);

/* Blocking PTY luna-send call for the standalone recovery daemon (honors HOMEPLUS_RECOVERY_LUNA). */
cJSON *dhg_luna_exec(const char *uri, const cJSON *params, char *err, size_t errcap);

/* Standalone CLI entrypoint when argv[1] is "--default-home-guard". Returns process exit code. */
int default_home_guard_main(int argc, char **argv);

#endif /* HOMEPLUS_SVC_DEFAULT_HOME_GUARD_H */
