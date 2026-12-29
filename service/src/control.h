/* Home+ native service: Control Center quick controls.
 * Catalogue, 4-column tile layout (MAX_UNITS=28, pinned settings), TV power,
 * settingsservice, sleep timer, inputs, network, and extra controls (e.g. ambient). */
#ifndef HOMEPLUS_SVC_CONTROL_H
#define HOMEPLUS_SVC_CONTROL_H

#include "cJSON.h"

typedef struct Control Control;

typedef void (*ControlBoolCb)(int ok, void *ctx);
/* available: 0/1; on: -1 (JSON null), 0 (false), 1 (true).
 * value, title_override, and err are borrowed (may be NULL). */
typedef void (*ControlReadCb)(int available, int on, const char *value,
                              const char *title_override, const char *err, void *ctx);
/* err == NULL on success, else borrowed error message. */
typedef void (*ControlDoneCb)(const char *err, void *ctx);
/* On success: err == NULL and result != NULL (ownership transfers to caller; free with cJSON_Delete).
 * On error: err != NULL (borrowed) and result == NULL. */
typedef void (*ControlJsonCb)(cJSON *result, const char *err, void *ctx);

typedef struct {
    const char *id;
    const char *title;       /* English literal (translated via tr()) */
    const char *short_title; /* optional short tile label (translated via tr()), or NULL */
    const char *kind;        /* "action", "opens", "list", "stepper", "switch" */
    const char *icon;
    const char *group;       /* English literal (translated via tr()) */
    const char *sizes[4];    /* NULL-terminated list of "small"/"wide"/"large" */
    int pinned;
    void *ctx;
    void (*available)(void *ctx, ControlBoolCb cb, void *cb_ctx); /* NULL => always true */
    void (*read)(void *ctx, ControlReadCb cb, void *cb_ctx);      /* NULL => none */
    void (*run)(void *ctx, ControlDoneCb cb, void *cb_ctx);       /* NULL => not runnable */
} ControlExtra;

typedef struct {
    cJSON *(*read_config)(void *ctx);                 /* NULL -> config_read() */
    int (*write_config)(const cJSON *cfg, void *ctx); /* NULL -> config_write() */
    int (*live_tv)(void *ctx);                        /* whether webOS has Live TV (CONTROL_LIVE_TV); -1: not known yet. NULL
                                                       * or -1: webOS is asked for all its apps, for that alone */
    void *config_ctx;                                 /* the three's */
    const ControlExtra *extra;                        /* optional array (deep-copied) */
    int extra_count;
} ControlOpts;

Control *control_new(const ControlOpts *opts);
void control_free(Control *ctrl);

/* The inputs, as the state lists them: Live TV if webOS has it, then each port of eim's getAllInputStatus (NULL: none),
 * followed by the devices behind another on it: [{"appId","label","device","plugged"}]. Caller owns. */
#define CONTROL_LIVE_TV "com.webos.app.livetv"
cJSON *control_inputs(const cJSON *eim, int live_tv);
/* Whether the TV has Live TV: yes if it's listed, else as webOS says of the app itself, asked once and kept. When it
 * doesn't answer (2 s at most) cb gets 0, and the next call asks again. */
void control_check_live_tv(int listed, ControlBoolCb cb, void *ctx);

/* What applicationManager/launch takes to open an app by its id, or an input as the state's inputs name it:
 * {"id": id}, or for a device behind another on a port ("<app>#<CEC uniqueId>#<physical address in hex, or
 * nothing>") {"id": app, "params": {"id": "uniqueId", "value": "<uniqueId>"}}, with "PhysicalAddress" in
 * params if it has one. {} for a NULL id. Caller owns. */
cJSON *control_input_launch(const char *id);

/* Validates and normalizes a saved layout array (max 28 units, pinned settings,
 * deduplicated, valid sizes; falls back to default 11-tile layout if empty/invalid).
 * Returns newly allocated cJSON array (caller owns). */
cJSON *control_clean(const Control *ctrl, const cJSON *list);

/* Returns the active normalized layout from config.json (or default). Caller owns. */
cJSON *control_layout(const Control *ctrl);

/* Queries TV state, all catalogue availabilities, and placed control readings.
 * Invokes cb on the loop thread with the state JSON object (caller owns). */
void control_state(Control *ctrl, ControlJsonCb cb, void *ctx);

/* The last such state, with the changes made since, at once: nothing is asked of the TV, so what was changed with LG's
 * remote or its menus isn't in it yet. NULL when there's none (none read yet, the controls on show or the language
 * changed since). Caller owns. */
cJSON *control_last(Control *ctrl);

/* Executes a Control Center action ("powerOff", "screenOff", "sound", "sleepTimer",
 * "pictureMode", "eyeComfort", "input", "run", "layout", "reset").
 * value may be NULL; body may be NULL (used by "layout" for body.controls).
 * Invokes cb on the loop thread with the result JSON object (caller owns) or err. */
void control_act(Control *ctrl, const char *action, const char *value,
                 const cJSON *body, ControlJsonCb cb, void *ctx);

/* The same, with the action and the value (of any type) taken from a JSON request body. With "quick": true, control_last()
 * then has the control's new value. */
void control_act_body(Control *ctrl, const cJSON *body, ControlJsonCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_CONTROL_H */
