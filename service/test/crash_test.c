/* A crash of the service starts it again, up to a limit (service/src/crash.c). This program is its own stand-in: run
 * with a folder, it's a service that crashes at once. */
#include "crash.h"
#include "util.h"

#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void path(char *out, size_t size, const char *dir, const char *name)
{
    snprintf(out, size, "%s/%s", dir, name);
}

static void add(const char *file, const char *text)
{
    FILE *f = fopen(file, "a");
    assert(f);
    fputs(text, f);
    fclose(f);
}

static volatile int enough;

static int __attribute__((noinline)) deeper(int n)
{
    volatile char room[512];
    memset((char *)room, n, sizeof room);
    return enough ? 0 : deeper(n + 1) + room[n % 512];
}

static void *deep_thread(void *unused)
{
    crash_thread();
    deeper(0);
    return NULL;
}

static int service(char **argv)
{
    char log[512], runs[512], line[64];
    path(log, sizeof log, argv[1], "log");
    path(runs, sizeof runs, argv[1], "runs");
    crash_init(argv, log);
    snprintf(line, sizeof line, "%d %d\n", crash_count(), (int)getpid());
    add(runs, line);
    if (!strcmp(argv[2], "updated")) { /* an update has put another program in its place, before it crashed */
        add(runs, exe_dir());
        add(runs, "\n");
        remove(argv[0]);
        add(argv[0], "another program");
    }
    if (!strcmp(argv[2], "settles") && crash_count() == 2) {
        crash_settled(); /* it ran on for a while: the next crash counts as the first */
        add(runs, "settled\n");
        setenv("SETTLED", "1", 1);
        argv[2] = "again";
    }
    if (!strcmp(argv[2], "deep")) deeper(0);
    if (!strcmp(argv[2], "deep in a thread")) {
        pthread_t th;
        assert(pthread_create(&th, NULL, deep_thread, NULL) == 0);
        pthread_join(th, NULL);
    }
    raise(crash_count() % 2 ? SIGABRT : SIGSEGV);
    return 0;
}

static void read_file(const char *dir, const char *name, char *out, size_t size)
{
    char file[512];
    path(file, sizeof file, dir, name);
    FILE *f = fopen(file, "r");
    assert(f);
    size_t n = fread(out, 1, size - 1, f);
    out[n] = '\0';
    fclose(f);
}

static int run(char *program, const char *dir, const char *how, pid_t *pid)
{
    char file[512];
    path(file, sizeof file, dir, "log");
    FILE *f = fopen(file, "w"); /* (the service's log is there before anything can crash) */
    assert(f);
    fputs("start\n", f);
    fclose(f);
    path(file, sizeof file, dir, "runs");
    remove(file);
    *pid = fork();
    assert(*pid >= 0);
    if (*pid == 0) {
        execl(program, program, dir, how, (char *)NULL);
        _exit(127);
    }
    int st;
    assert(waitpid(*pid, &st, 0) == *pid);
    return st;
}

int main(int argc, char **argv)
{
    if (argc > 2) return service(argv);
    char dir[] = "/tmp/homeplus-crash-XXXXXX", runs[1024], log[2048], want[1024];
    assert(mkdtemp(dir));
    pid_t pid;

    /* Three times again, each the same process, then it's left to webOS: ended by the signal */
    int st = run(argv[0], dir, "always", &pid);
    assert(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
    read_file(dir, "runs", runs, sizeof runs);
    snprintf(want, sizeof want, "0 %d\n1 %d\n2 %d\n3 %d\n", pid, pid, pid, pid);
    assert(!strcmp(runs, want));
    read_file(dir, "log", log, sizeof log);
    assert(!strncmp(log, "start\ncrashed: signal 11, address 0x", 36));
    int lines = 0;
    for (const char *p = log; (p = strstr(p, "crashed: signal ")); p++) lines++;
    assert(lines == 4);

    /* A stack that ran out, the main thread's or another's, is a crash like any other */
    static const char *const deep[] = { "deep", "deep in a thread" };
    for (int i = 0; i < 2; i++) {
        st = run(argv[0], dir, deep[i], &pid);
        assert(WIFSIGNALED(st) && WTERMSIG(st) != SIGABRT);
        read_file(dir, "runs", runs, sizeof runs);
        snprintf(want, sizeof want, "0 %d\n1 %d\n2 %d\n3 %d\n", pid, pid, pid, pid);
        assert(!strcmp(runs, want));
    }

    /* One that has run long enough starts counting afresh */
    st = run(argv[0], dir, "settles", &pid);
    assert(WIFSIGNALED(st));
    read_file(dir, "runs", runs, sizeof runs);
    snprintf(want, sizeof want, "0 %d\n1 %d\n2 %d\nsettled\n1 %d\n2 %d\n3 %d\n", pid, pid, pid, pid, pid, pid);
    assert(!strcmp(runs, want));

    char file[512];
#ifdef __linux__
    /* An update in its place: the same program goes on, and knows its folder (the certificates are there) */
    char copy[600];
    path(file, sizeof file, dir, "program");
    snprintf(copy, sizeof copy, "cp '%s' '%s'", argv[0], file);
    assert(system(copy) == 0);
    st = run(file, dir, "updated", &pid);
    assert(WIFSIGNALED(st));
    read_file(dir, "runs", runs, sizeof runs);
    snprintf(want, sizeof want, "0 %d\n%s\n1 %d\n%s\n2 %d\n%s\n3 %d\n%s\n", pid, dir, pid, dir, pid, dir, pid, dir);
    assert(!strcmp(runs, want));
    remove(file);
#endif
    path(file, sizeof file, dir, "runs");
    remove(file);
    path(file, sizeof file, dir, "log");
    remove(file);
    rmdir(dir);
    puts("crash_test: ok");
    return 0;
}
