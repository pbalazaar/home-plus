/* Home+'s service: the independent recovery of Default Home (service/default-home-guard.js was the old one).
 * It's this same program, started as "--default-home-guard --start|--watch|--restore <state.json>" from a copy beside
 * the state, <stateDir>/guard: outside the package, it survives Home+'s removal, and needs neither the service nor Node. */
#ifndef HOMEPLUS_SVC_DEFAULT_HOME_GUARD_H
#define HOMEPLUS_SVC_DEFAULT_HOME_GUARD_H

#include <stddef.h>
#include <sys/types.h>

#include "cJSON.h"

#define DHG_APP_ID "com.github.pbalazaar.homeplus"

/* An app's id: /^[a-zA-Z0-9._-]+$/ */
int dhg_valid_id(const char *s);
/* A defaultApps object whose "home" is absent, null, or an app's id */
int dhg_valid_home_obj(const cJSON *apps);
/* Whether two defaultApps objects have the same "home": absent, null and an id all differ */
int dhg_home_val_eq(const cJSON *a, const cJSON *b);
/* Whether two states are of the same change of Home (their "transaction") */
int dhg_same_transaction(const cJSON *a, const cJSON *b);

/* Reads state.json (the caller deletes it). NULL if it can't be read, with errno's value in *out_errno, or isn't a
 * state (EINVAL). */
cJSON *dhg_load(const char *file, int *out_errno);
/* Writes a JSON file (0600) so that a power cut leaves the old one or the new one. 0 ok, else -1 and errno. */
int dhg_atomic(const char *file, const cJSON *value);
/* Copies the program that's running to dst_path (0755), as durably, unless that's what is there. 0 ok, else -1 and
 * errno. */
int dhg_copy_self_durable(const char *dst_path);
/* Puts back in Home+'s config.json what state.previous says it had, and leaves the rest. 0 ok (also with no
 * config.json), else -1 and why in err. */
int dhg_restore_config(const cJSON *state, char *err, size_t errcap);
/* 0 ok, else -1 and errno (Linux; nothing to do elsewhere) */
int dhg_sync_dir(const char *dir);

/* Starts "<helper_bin> --default-home-guard <mode> <state_file>" in a session of its own, with none of this process's
 * descriptors: its output goes to <state_file>.log. The caller reaps it. -1 if it can't be started. */
pid_t dhg_spawn(const char *helper_bin, const char *mode, const char *state_file);

/* Asks webOS with luna-send (or HOMEPLUS_RECOVERY_LUNA) and waits for the answer (the caller deletes it). NULL if there
 * was none, and why in err. */
cJSON *dhg_luna_exec(const char *uri, const cJSON *params, char *err, size_t errcap);

/* The program's main() when argv[1] is "--default-home-guard": returns its exit code. */
int default_home_guard_main(int argc, char **argv);

#endif /* HOMEPLUS_SVC_DEFAULT_HOME_GUARD_H */
