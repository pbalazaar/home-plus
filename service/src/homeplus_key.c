/* homeplus-key home|settings|input: what LG Input Hook's binds for those keys run (home.c writes the scripts that do). It
 * hands the key to Home+'s service, POST /api/key, and ends with 0 once that has taken it; otherwise (no answer in two
 * seconds, say) the script does what the key does without Home+.
 * It's a program of its own, needing the C library alone, since all of it is time between the press and the screen: a
 * shell, cat and curl did this before, and luna-send for the Home button. */
#include "service.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The token the service writes for the launcher, in the launcher's folder beside this one's */
static int read_token(char *out, size_t cap)
{
    char exe[1024] = "", path[1200];
    const char *file = getenv("HOMEPLUS_TOKEN_FILE");
    if (!file) {
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n > 0) exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (!slash) return 0;
        *slash = '\0';
        snprintf(path, sizeof path, "%s/../../applications/" NATIVE_ID "/api-token", exe);
        file = path;
    }
    FILE *f = fopen(file, "r");
    size_t n = f ? fread(out, 1, cap - 1, f) : 0;
    if (f) fclose(f);
    out[n] = '\0';
    out[strcspn(out, "\r\n")] = '\0';
    return out[0] != '\0';
}

int main(int argc, char **argv)
{
    const char *key = argc == 2 ? argv[1] : "", *port = getenv("HOMEPLUS_PORT");
    if (strcmp(key, "home") && strcmp(key, "settings") && strcmp(key, "input")) {
        fprintf(stderr, "usage: homeplus-key home|settings|input\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    alarm(2);
    char token[128], req[600];
    if (!read_token(token, sizeof token)) return 1;
    int at = port && atoi(port) > 0 ? atoi(port) : DEFAULT_HTTP_PORT;
    int len = snprintf(req, sizeof req,
                       "POST /api/key HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nX-Homeplus-Token: %s\r\nContent-Type: application/json\r\n"
                       "Content-Length: %d\r\nConnection: close\r\n\r\n{\"key\":\"%s\"}", at, token, (int)strlen(key) + 10, key);

    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((unsigned short)at), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) != 0) return 1;
    for (int done = 0; done < len;) {
        ssize_t n = write(fd, req + done, (size_t)(len - done));
        if (n <= 0) return 1;
        done += (int)n;
    }
    char head[16]; /* "HTTP/1.1 200" */
    size_t have = 0;
    while (have < 12) {
        ssize_t n = read(fd, head + have, 12 - have);
        if (n <= 0) return 1;
        have += (size_t)n;
    }
    return memcmp(head, "HTTP/1.", 7) || head[9] != '2';
}
