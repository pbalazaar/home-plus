/* Home+'s service: started again after a crash. See crash.h. */
#include "crash.h"

#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#define STACK_BYTES 32768 /* (the least it takes) */
#else
#include <ucontext.h>
#define STACK_BYTES 16384
#endif

static const int SIGNALS[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };

static char count[] = "HOMEPLUS_CRASHES=0"; /* in the environment, which the next one inherits */
#define DIGIT count[sizeof count - 2]

static char **args;
static char log_file[1024], program[1024];
static int most_fds;

#if defined(__linux__) && (defined(__arm__) || defined(__aarch64__))
#define PLACES
extern const char __executable_start[]; /* where the program was loaded (GNU ld's) */
#endif

static char *put(char *at, const char *text)
{
    while (*text) *at++ = *text++;
    return at;
}

static char *put_hex(char *at, uintptr_t v)
{
    char digits[2 * sizeof v];
    int n = 0;
    do {
        digits[n++] = "0123456789abcdef"[v & 15];
        v >>= 4;
    } while (v);
    at = put(at, "0x");
    while (n) *at++ = digits[--n];
    return at;
}

/* Where it was: the program counter and the caller's, from where the program was loaded, for addr2line with the
 * build's homeplus-service.debug */
static char *put_place(char *at, void *context)
{
#ifdef PLACES
    const ucontext_t *u = context;
#ifdef __arm__
    uintptr_t pc = u->uc_mcontext.arm_pc, lr = u->uc_mcontext.arm_lr;
#else
    uintptr_t pc = u->uc_mcontext.pc, lr = u->uc_mcontext.regs[30];
#endif
    uintptr_t base = (uintptr_t)__executable_start;
    at = put(at, " at ");
    at = put_hex(at, pc - base);
    at = put(at, ", from ");
    at = put_hex(at, lr - base);
#endif
    return at;
}

/* Only system calls here: what the crash interrupted may have held any lock */
static void on_crash(int sig, siginfo_t *info, void *context)
{
    char line[160], *at = put(line, "crashed: signal ");
    if (sig > 9) *at++ = (char)('0' + sig / 10);
    *at++ = (char)('0' + sig % 10);
    if (sig != SIGABRT) {
        at = put(at, ", address ");
        at = put_hex(at, (uintptr_t)info->si_addr);
    }
    at = put_place(at, context);
    *at++ = '\n';
    int log = open(log_file, O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
    if (log >= 0) (void)!write(log, line, (size_t)(at - line));

    if (DIGIT < '0' + CRASH_MOST) {
        DIGIT++;
        for (int fd = 3; fd < most_fds; fd++) close(fd);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        execv(program, args);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void crash_thread(void)
{
    static __thread char stack[STACK_BYTES] __attribute__((aligned(16)));
    stack_t has;
    if (sigaltstack(NULL, &has) != 0 || !(has.ss_flags & SS_DISABLE)) return; /* (AddressSanitizer's own) */
    sigaltstack(&(stack_t){ .ss_sp = stack, .ss_size = sizeof stack }, NULL);
}

void crash_init(char **argv, const char *log_path)
{
    args = argv;
    snprintf(log_file, sizeof log_file, "%s", log_path);
#ifdef __APPLE__
    uint32_t size = sizeof program;
    if (_NSGetExecutablePath(program, &size) != 0) return;
#else
    snprintf(program, sizeof program, "/proc/self/exe"); /* (even one an update has replaced meanwhile) */
#endif
    const char *before = getenv("HOMEPLUS_CRASHES");
    if (before && *before >= '0' && *before <= '9' && !before[1]) DIGIT = *before;
    putenv(count);
    struct rlimit most;
    most_fds = getrlimit(RLIMIT_NOFILE, &most) == 0 && most.rlim_cur < 65536 ? (int)most.rlim_cur : 65536;

    crash_thread();
    struct sigaction act = { .sa_sigaction = on_crash, .sa_flags = SA_SIGINFO | SA_ONSTACK };
    sigemptyset(&act.sa_mask);
    for (size_t i = 0; i < sizeof SIGNALS / sizeof *SIGNALS; i++) sigaction(SIGNALS[i], &act, NULL);
}

int crash_count(void)
{
    return DIGIT - '0';
}

void crash_settled(void)
{
    DIGIT = '0';
}
