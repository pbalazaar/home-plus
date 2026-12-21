/* Home+ native service: Luna caller allowlist (service/callers.js parity). */
#ifndef HOMEPLUS_SVC_CALLERS_H
#define HOMEPLUS_SVC_CALLERS_H

/* 1 if sender is luna-send (com.webos.lunasend-<digits>) or Home+ launcher, else 0. */
int callers_trusted(const char *sender);

#endif /* HOMEPLUS_SVC_CALLERS_H */
