/* Home+ native service: the TV's inputs, for the launcher's row and app grid.
 * webOS's eim says what's plugged in: it's asked along with the apps
 * (apps.c), and followed while Home+ is up. */
#ifndef HOMEPLUS_SVC_INPUTS_H
#define HOMEPLUS_SVC_INPUTS_H

#include "cJSON.h"
#include "loop.h"

typedef struct Inputs Inputs;

enum { INPUTS_ROW = 1, INPUTS_GRID = 2 };
int inputs_mode(const cJSON *prefs);

typedef struct {
    Loop *loop;
    void (*emit)(const char *event, void *ctx); /* "apps": the launcher is to ask for its apps again */
    void *ctx;
    int wait_ms;  /* 0: 2 s, as long as the apps wait for eim */
    int retry_ms; /* 0: following them again takes 10 s once it has ended, 30 s if it couldn't begin */
} InputsOpts;

Inputs *inputs_new(const InputsOpts *opts);
void inputs_free(Inputs *in); /* (whoever still waits is told: no row) */

/* Follows them: a device turned on or off, plugged in or out, or named otherwise is an "apps" while either location is on. */
void inputs_start(Inputs *in);

/* eim's getAllInputStatus (borrowed), or NULL for no inputs: it's off, or eim hasn't said in time. What it says after that
 * is kept for whoever asks next, and an "apps" has the launcher do so. May call back before it returns. */
typedef void (*InputsCb)(const cJSON *eim, void *ctx);
void inputs_ask(Inputs *in, InputsCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_INPUTS_H */
