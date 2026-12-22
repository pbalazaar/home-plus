/* Home+'s service: started again after a crash. The Home button is this service's, and webOS starts a service only when
 * something asks for it, so one that crashed would leave the button to LG until then. It says so at the end of its log
 * and becomes itself again: the same process, so it's still root and webOS's own record of it still holds. */
#ifndef HOMEPLUS_SVC_CRASH_H
#define HOMEPLUS_SVC_CRASH_H

#define CRASH_MOST 3 /* so many in a row, and it's left to webOS */

/* argv: what it was started with, and is again */
void crash_init(char **argv, const char *log_path);
/* First thing in every other thread: a stack for the crash handler, as the thread's own may be what ran out */
void crash_thread(void);
/* How many crashes in a row came before this start */
int crash_count(void);
/* It has run long enough: the next crash is the first again */
void crash_settled(void);

#endif
