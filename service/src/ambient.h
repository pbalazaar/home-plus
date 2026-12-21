/* Home+ native service: Ambient light controls — HyperHDR LEDs & PicCap capture
 * (service/ambient.js parity). Exposes two ControlExtra entries for Control Center
 * plus PicCap pause/resume for Blur Over Video in the overlay. */
#ifndef HOMEPLUS_SVC_AMBIENT_H
#define HOMEPLUS_SVC_AMBIENT_H

#include "control.h"
#include "loop.h"
#include "work.h"

typedef struct Ambient Ambient;

/* Creates ambient controller; snapshots env overrides (HOMEPLUS_HYPERHDR,
 * HOMEPLUS_HYPERHDR_DIR, HOMEPLUS_PICCAP_DIR, HOMEPLUS_PICCAP_PAUSED,
 * HOMEPLUS_PICCAP_AGAIN_MS) and schedules stale paused-mark recovery if present. */
Ambient *ambient_new(Loop *loop, WorkPool *work);
void ambient_free(Ambient *amb);

/* Returns the 2 ControlExtra descriptors ([0]=ambientLight, [1]=screenCapture)
 * suitable for ControlOpts.extra. Valid while amb is alive. */
const ControlExtra *ambient_controls(const Ambient *amb, int *out_count);

/* Convenience check: 1 if PicCap service dir exists, 0 otherwise. */
int ambient_piccap_installed(const Ambient *amb);

/* Blur Over Video: pauses PicCap capture while overlay is open.
 * Calls cb(1, ctx) if PicCap was capturing (or already paused awaiting resume) and
 * is now paused; cb(0, ctx) otherwise. */
void ambient_pause_capture(Ambient *amb, ControlBoolCb cb, void *ctx);

/* Schedules PicCap restart after HOMEPLUS_PICCAP_AGAIN_MS (default 2000ms)
 * unless reopened or turned off by the user in between. */
void ambient_resume_capture(Ambient *amb);

#endif /* HOMEPLUS_SVC_AMBIENT_H */
