/* Home+ native service: unit tests for images.{c,h} covering all test/images.test.js cases. */
#include "http_client.h"
#include "http_server.h"
#include "images.h"
#include "loop.h"
#include "util.h"
#include "work.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

/* ------------------------------------------------------------------ upstream mock server */

typedef struct {
    int listen_fd;
    int port;
    pthread_t tid;
    atomic_int running;
    atomic_int x_hits, later;
    atomic_int trickle_hungup;
    atomic_int endless_hungup;
} ArtMock;

static int send_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t k = send(fd, p, len, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        p += k;
        len -= (size_t)k;
    }
    return 0;
}

static void *art_client(void *arg)
{
    struct { ArtMock *m; int fd; } *p = arg;
    ArtMock *m = p->m;
    int fd = p->fd;
    free(p);

    char req[4096] = "";
    size_t n = 0;
    while (n < sizeof req - 1 && !strstr(req, "\r\n\r\n")) {
        ssize_t k = recv(fd, req + n, sizeof req - 1 - n, 0);
        if (k <= 0) break;
        n += (size_t)k;
        req[n] = '\0';
    }
    char path[512] = "";
    sscanf(req, "%*s %511s", path);

    if (strcmp(path, "/ok") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: 9\r\n\r\na picture";
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/png") == 0) {
        const unsigned char png[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 1, 2 };
        const char *h = "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: 10\r\n\r\n";
        send_all(fd, h, strlen(h));
        send_all(fd, png, sizeof png);
    } else if (strcmp(path, "/big-cl") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: 9437184\r\n\r\n";
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/big-stream") == 0) {
        /* Over 64 KB custom cap without declaring Content-Length */
        const char *h = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nTransfer-Encoding: chunked\r\n\r\n";
        send_all(fd, h, strlen(h));
        char blk[4096];
        memset(blk, 'X', sizeof blk);
        for (int i = 0; i < 30; i++) {
            if (send_all(fd, "1000\r\n", 6) != 0 || send_all(fd, blk, sizeof blk) != 0 || send_all(fd, "\r\n", 2) != 0) break;
        }
        send_all(fd, "0\r\n\r\n", 5);
    } else if (strcmp(path, "/hang") == 0) {
        char c;
        while (atomic_load(&m->running) && recv(fd, &c, 1, 0) > 0) {}
    } else if (strcmp(path, "/trickle") == 0) {
        const char *h = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nTransfer-Encoding: chunked\r\n\r\n";
        send_all(fd, h, strlen(h));
        for (int i = 0; i < 60 && atomic_load(&m->running); i++) {
            if (send_all(fd, "1\r\nx\r\n", 6) != 0) {
                atomic_store(&m->trickle_hungup, 1);
                break;
            }
            usleep(40000);
        }
    } else if (strcmp(path, "/slow-complete") == 0 || strcmp(path, "/twice") == 0) {
        const char *h = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nTransfer-Encoding: chunked\r\n\r\n";
        send_all(fd, h, strlen(h));
        for (int i = 0; i < 4; i++) {
            if (send_all(fd, "1\r\nK\r\n", 6) != 0) break;
            usleep(60000);
        }
        send_all(fd, "0\r\n\r\n", 5);
    } else if (strcmp(path, "/endless") == 0) {
        const char *h = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nTransfer-Encoding: chunked\r\n\r\n";
        send_all(fd, h, strlen(h));
        for (int i = 0; i < 200 && atomic_load(&m->running); i++) {
            if (send_all(fd, "1\r\ne\r\n", 6) != 0) {
                atomic_store(&m->endless_hungup, 1);
                break;
            }
            usleep(40000);
        }
    } else if (strcmp(path, "/redir-tv") == 0) {
        char r[256];
        snprintf(r, sizeof r, "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%d/x\r\nContent-Length: 0\r\n\r\n",
                 m->port);
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/x") == 0) {
        atomic_fetch_add(&m->x_hits, 1);
        const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecret";
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/redir-back") == 0) { /* (a browser reads '\\' as '/': this is the TV all the same) */
        char r[256];
        snprintf(r, sizeof r, "HTTP/1.1 302 Found\r\nLocation: \\\\127.0.0.1:%d\\x\r\nContent-Length: 0\r\n\r\n",
                 m->port);
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/rel") == 0) {
        const char *r = "HTTP/1.1 300 Choose\r\nLocation: ok\r\nContent-Length: 0\r\n\r\n";
        send_all(fd, r, strlen(r));
    } else if (strncmp(path, "/chain/", 7) == 0 && atoi(path + 7) > 0) {
        char r[256];
        snprintf(r, sizeof r, "HTTP/1.1 302 Found\r\nLocation: /chain/%d\r\nContent-Length: 0\r\n\r\n",
                 atoi(path + 7) - 1);
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/chain/0") == 0 || strcmp(path, "/a%20b%C3%A9.jpg") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: 9\r\n\r\na picture";
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/bad-type") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\rX-Evil: 1\r\nContent-Length: 1\r\n\r\nx";
        send_all(fd, r, strlen(r));
    } else if (strncmp(path, "/says/", 6) == 0) {
        char r[96];
        snprintf(r, sizeof r, "HTTP/1.1 %d Whatever\r\nContent-Length: 0\r\n\r\n", atoi(path + 6));
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/later") == 0) { /* (its server is starting) */
        const char *r = atomic_fetch_add(&m->later, 1) ? "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: 9\r\n\r\na picture"
                                                       : "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\n\r\n";
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/slow-404") == 0) {
        usleep(150000);
        const char *r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        send_all(fd, r, strlen(r));
    } else if (strcmp(path, "/fallback-2") == 0 || strcmp(path, "/fallback-ok") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: 9\r\n\r\nthumbnail";
        send_all(fd, r, strlen(r));
    } else {
        const char *r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        send_all(fd, r, strlen(r));
    }

    close(fd);
    return NULL;
}

static void *art_accept(void *arg)
{
    ArtMock *m = arg;
    while (atomic_load(&m->running)) {
        int fd = accept(m->listen_fd, NULL, NULL);
        if (fd < 0) break;
        struct { ArtMock *m; int fd; } *p = malloc(sizeof *p);
        p->m = m;
        p->fd = fd;
        pthread_t t;
        if (pthread_create(&t, NULL, art_client, p) == 0) pthread_detach(t);
        else { close(fd); free(p); }
    }
    return NULL;
}

static int art_start(ArtMock *m)
{
    memset(m, 0, sizeof *m);
    m->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    setsockopt(m->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (bind(m->listen_fd, (struct sockaddr *)&a, sizeof a) != 0 ||
        listen(m->listen_fd, 64) != 0 ||
        getsockname(m->listen_fd, (struct sockaddr *)&a, &al) != 0) {
        close(m->listen_fd);
        return -1;
    }
    m->port = ntohs(a.sin_port);
    atomic_store(&m->running, 1);
    pthread_create(&m->tid, NULL, art_accept, m);
    return 0;
}

static void art_stop(ArtMock *m)
{
    atomic_store(&m->running, 0);
    shutdown(m->listen_fd, SHUT_RDWR);
    close(m->listen_fd);
    pthread_join(m->tid, NULL);
}

static void *loop_thread_fn(void *arg)
{
    loop_run((Loop *)arg);
    return NULL;
}

static void img_http_handler(HttpReq *req, void *ctx)
{
    Images *im = ctx;
    const char *p = http_req_path(req);
    if (strncmp(p, "/img/", 5) == 0) {
        images_serve(im, req, p + 5);
        return;
    }
    http_reply_empty(req, 404);
}

static int has_part_files(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    int found = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t l = strlen(de->d_name);
        if (l > 5 && strcmp(de->d_name + l - 5, ".part") == 0) {
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

static int file_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

/* A picture whose length was passed on is whole for whoever asked a moment before it's in the cache */
static int comes_to_exist(const char *p)
{
    for (int i = 0; i < 80 && !file_exists(p); i++) usleep(25000);
    return file_exists(p);
}

typedef struct {
    char url[128];
    int ok;
} Ask;

static void *ask_fn(void *arg)
{
    Ask *a = arg;
    HttpClientReq req = { .url = a->url, .timeout_ms = 2000 };
    HttpClientResp r;
    a->ok = http_fetch(&req, NULL, &r) == 0 && r.status == 200 && r.body && !strcmp(r.body, "KKKK");
    http_client_resp_free(&r);
    return NULL;
}

static void test_images_proxy_and_cache(void)
{
    puts("images: proxy, disk cache, PNG/JPEG detection, size cap, timeout, deadline, fallback, SSRF, LRU, hangup");

    ArtMock art;
    CHECK(art_start(&art) == 0, "art_start");
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", art.port);
    setenv("HOMEPLUS_PREVIEW_ART", base, 1);
    unsetenv("HOMEPLUS_PREVIEW_ART_STRICT");

    char dir_tmpl[] = "/tmp/homeplus-images-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    CHECK(dir != NULL, "mkdtemp");
    char cache_dir[256];
    snprintf(cache_dir, sizeof cache_dir, "%s/images", dir);

    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 4);
    ImagesOpts opts = {
        .cache_dir = cache_dir,
        .max_entries = 32,
        .max_image_bytes = 64 * 1024, /* 64 KB cap for fast oversized stream test */
        .cache_max_bytes = 1024 * 1024,
        .timeout_ms = 350,
        .deadline_ms = 600,
        .trim_delay_ms = 5000
    };
    Images *im = images_new(loop, work, &opts);
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, img_http_handler, im);
    int port = http_server_port(srv);

    /* (https:// goes to the mock, past the check on the address it resolves to: how a redirect can be followed here) */
    setenv("HOMEPLUS_PREVIEW_HTTPS", base, 1);

    /* Register test URLs BEFORE starting loop thread */
    char p_ok[32], p_png[32], p_bigcl[32], p_bigst[32], p_hang[32], p_trickle[32], p_redir[32], p_fb[32], p_slow[32];
    char u[160], fb_u[160];
    snprintf(u, sizeof u, "%s/ok", base);            images_register(im, u, NULL, p_ok, sizeof p_ok);
    snprintf(u, sizeof u, "%s/png", base);           images_register(im, u, NULL, p_png, sizeof p_png);
    snprintf(u, sizeof u, "%s/big-cl", base);        images_register(im, u, NULL, p_bigcl, sizeof p_bigcl);
    snprintf(u, sizeof u, "%s/big-stream", base);    images_register(im, u, NULL, p_bigst, sizeof p_bigst);
    snprintf(u, sizeof u, "%s/hang", base);          images_register(im, u, NULL, p_hang, sizeof p_hang);
    snprintf(u, sizeof u, "%s/trickle", base);       images_register(im, u, NULL, p_trickle, sizeof p_trickle);
    snprintf(u, sizeof u, "%s/redir-tv", base);      images_register(im, u, NULL, p_redir, sizeof p_redir);
    char p_back[32];
    images_register(im, "https://art.invalid/redir-back", NULL, p_back, sizeof p_back);
    snprintf(u, sizeof u, "%s/missing", base);
    snprintf(fb_u, sizeof fb_u, "%s/fallback-ok", base);
    images_register(im, u, fb_u, p_fb, sizeof p_fb);
    snprintf(u, sizeof u, "%s/slow-complete", base); images_register(im, u, NULL, p_slow, sizeof p_slow);
    char p_rel[32], p_chain4[32], p_chain5[32], p_spaces[32], p_badtype[32], p_gone[32];
    char gone_fb[160];
    images_register(im, "https://art.invalid/rel", NULL, p_rel, sizeof p_rel);
    images_register(im, "https://art.invalid/chain/4", NULL, p_chain4, sizeof p_chain4);
    images_register(im, "https://art.invalid/chain/5", NULL, p_chain5, sizeof p_chain5);
    snprintf(u, sizeof u, " %s/a b\xC3\xA9.jpg#top\n", base); images_register(im, u, NULL, p_spaces, sizeof p_spaces);
    snprintf(u, sizeof u, "%s/bad-type", base);      images_register(im, u, NULL, p_badtype, sizeof p_badtype);
    snprintf(u, sizeof u, "%s/slow-404", base);
    snprintf(gone_fb, sizeof gone_fb, "%s/fallback-2", base);
    images_register(im, u, gone_fb, p_gone, sizeof p_gone);
    char p_twice[32];
    snprintf(u, sizeof u, "%s/twice", base);
    images_register(im, u, NULL, p_twice, sizeof p_twice);

    /* what the launcher is told: 503, not now; 404, there's none; of two addresses, that either may have it later */
    struct { const char *url, *fallback; int status; const char *body; char path[32]; } told[] = {
        { "/later", NULL, 503, "" }, { "/later", NULL, 200, "a picture" }, /* (asked again, it's there) */
        { "/says/429", NULL, 503, "" }, { "/says/408", NULL, 503, "" }, { "/says/500", NULL, 503, "" },
        { "/says/403", NULL, 404, "" }, { "/says/410", NULL, 404, "" }, { "/says/304", NULL, 404, "" },
        { "http://nobody.invalid/x", NULL, 503, "" }, /* (as with no network: its name isn't known) */
        { "/says/503", "/says/404", 503, "" }, { "/says/404", "/says/503", 503, "" }, { "/says/404", "/says/410", 404, "" },
        { "/says/500", "/fallback-ok", 200, "thumbnail" },
    };
    const size_t ntold = sizeof told / sizeof told[0];
    for (size_t i = 0; i < ntold; i++) {
        snprintf(u, sizeof u, "%s%s", told[i].url[0] == '/' ? base : "", told[i].url);
        snprintf(fb_u, sizeof fb_u, "%s%s", base, told[i].fallback ? told[i].fallback : "");
        images_register(im, u, told[i].fallback ? fb_u : NULL, told[i].path, sizeof told[i].path);
    }

    pthread_t tid;
    pthread_create(&tid, NULL, loop_thread_fn, loop);

    for (size_t i = 0; i < ntold; i++) {
        char url[128];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, told[i].path);
        HttpClientReq req = { .url = url, .timeout_ms = 3000 };
        HttpClientResp r;
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == told[i].status && r.body && !strcmp(r.body, told[i].body),
              "%s%s%s -> %d (got %d %s)", told[i].url, told[i].fallback ? ", else " : "", told[i].fallback ? told[i].fallback : "",
              told[i].status, r.status, r.body ? r.body : r.error);
        http_client_resp_free(&r);
    }

    /* 1. Valid JPEG fetched & cached, then served from cache */
    {
        char url[128], kept[320];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_ok);
        snprintf(kept, sizeof kept, "%s/%s", cache_dir, p_ok + 5);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp r;
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 200 && strcmp(r.body, "a picture") == 0 &&
              http_resp_header(&r, "Cache-Control") && strcmp(http_resp_header(&r, "Cache-Control"), "max-age=86400") == 0,
              "ok picture fetched (status=%d err=%s)", r.status, r.error);
        http_client_resp_free(&r);
        CHECK(comes_to_exist(kept), "picture cached on disk");

        /* Second fetch hits cache (and sets exact Content-Length) */
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 200 && r.content_length == 9 &&
              strcmp(r.body, "a picture") == 0, "cached JPEG served");
        http_client_resp_free(&r);

        /* ...and is dated to today, by a write only when it wasn't: the oldest go first. Never back: as the TV starts, its
         * clock may still be years behind */
        const time_t now = time(NULL), dates[] = { now - 3600, now - 2 * 86400, now + 7 * 86400 };
        for (int i = 0; i < 3; i++) {
            struct timeval tv[2] = { { dates[i], 0 }, { dates[i], 0 } };
            struct stat st = { 0 };
            CHECK(utimes(kept, tv) == 0 && http_fetch(&req, NULL, &r) == 0 && r.status == 200, "shown again");
            http_client_resp_free(&r);
            CHECK(stat(kept, &st) == 0 && (i != 1 ? st.st_mtime == dates[i] : st.st_mtime >= now && st.st_mtime < now + 60),
                  "a picture dated %ld s from now: %ld", (long)(dates[i] - now), (long)(st.st_mtime - now));
        }
    }

    /* 2. Cached PNG gets image/png via 0x89 magic byte */
    {
        char url[128];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_png);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp r;
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 200 && r.body_len == 10, "PNG fetched");
        http_client_resp_free(&r);
        char kept[320];
        snprintf(kept, sizeof kept, "%s/%s", cache_dir, p_png + 5);
        CHECK(comes_to_exist(kept), "PNG cached on disk");
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 200 &&
              http_resp_header(&r, "Content-Type") && strcmp(http_resp_header(&r, "Content-Type"), "image/png") == 0,
              "cached PNG detected as image/png");
        http_client_resp_free(&r);
    }

    /* 3. Declared Content-Length > cap refused up front with 502; streaming > cap aborted & not cached */
    {
        char url[128], kept[320];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_bigcl);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp r;
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 502, "big Content-Length -> 502 (got %d)", r.status);
        http_client_resp_free(&r);

        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_bigst);
        snprintf(kept, sizeof kept, "%s/%s", cache_dir, p_bigst + 5);
        HttpClientReq req2 = { .url = url, .timeout_ms = 2000 };
        int rc = http_fetch(&req2, NULL, &r);
        CHECK(rc < 0 || r.status != 200, "big stream aborted (rc=%d status=%d)", rc, r.status);
        http_client_resp_free(&r);
        usleep(40000);
        CHECK(!file_exists(kept) && !has_part_files(cache_dir), "oversized stream not kept & no .part left");
    }

    /* 4. Hanging server times out -> 503 */
    {
        char url[128];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_hang);
        HttpClientReq req = { .url = url, .timeout_ms = 3000 };
        HttpClientResp r;
        int64_t t0 = monotonic_ms();
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 503, "hang -> 503 (status=%d err=%s)", r.status, r.error);
        int64_t dt = monotonic_ms() - t0;
        CHECK(dt >= 250 && dt < 2000, "hang timed out in %lld ms", (long long)dt);
        http_client_resp_free(&r);
    }

    /* 5. Trickling server cut off at total deadline (600 ms), incomplete to client, nothing kept */
    {
        char url[128], kept[320];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_trickle);
        snprintf(kept, sizeof kept, "%s/%s", cache_dir, p_trickle + 5);
        HttpClientReq req = { .url = url, .timeout_ms = 3000 };
        HttpClientResp r;
        int64_t t0 = monotonic_ms();
        int rc = http_fetch(&req, NULL, &r);
        int64_t dt = monotonic_ms() - t0;
        CHECK(rc < 0 && r.err == HTTP_ERR_TRUNCATED, "trickle aborted mid-stream (rc=%d err=%d)", rc, r.err);
        CHECK(dt >= 450 && dt < 2500, "trickle stopped at deadline %lld ms", (long long)dt);
        http_client_resp_free(&r);
        for (int i = 0; i < 30 && !atomic_load(&art.trickle_hungup); i++) usleep(20000);
        CHECK(atomic_load(&art.trickle_hungup) == 1, "upstream trickler hung up on");
        CHECK(!file_exists(kept) && !has_part_files(cache_dir), "trickled partial deleted");
    }

    /* 6. Redirect to 127.0.0.1 refused with 502 and /x never hit */
    {
        char url[128];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_redir);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp r;
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 502, "redirect to TV -> 502 (got %d)", r.status);
        CHECK(atomic_load(&art.x_hits) == 0, "/x never fetched (%d)", atomic_load(&art.x_hits));
        http_client_resp_free(&r);

        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_back);
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 502 && atomic_load(&art.x_hits) == 0,
              "redirect with backslashes to TV -> 502 (got %d, /x %d)", r.status, atomic_load(&art.x_hits));
        http_client_resp_free(&r);
    }

    /* 7. Fallback URL fetched when primary 404s, cached under fallback's own key */
    {
        char url[128], primary_kept[320], fb_key[17], fb_kept[320];
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, p_fb);
        snprintf(primary_kept, sizeof primary_kept, "%s/%s", cache_dir, p_fb + 5);
        images_key(fb_u, NULL, fb_key);
        snprintf(fb_kept, sizeof fb_kept, "%s/%s", cache_dir, fb_key);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp r;
        CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == 200 && strcmp(r.body, "thumbnail") == 0,
              "fallback served thumbnail (status=%d body=%s)", r.status, r.body ? r.body : "");
        http_client_resp_free(&r);
        CHECK(!file_exists(primary_kept) && comes_to_exist(fb_kept), "cached under fallback key only");
    }

    /* redirects: any 3xx with a Location, relative too, 4 of them at most; addresses as a browser sends them */
    {
        struct { const char *path; int status; const char *body; } cases[] = {
            { p_rel, 200, "a picture" },
            { p_chain4, 200, "a picture" },
            { p_chain5, 404, "" },
            { p_spaces, 200, "a picture" },
            { p_badtype, 502, "" },
            { "/img/0123456789abcdef", 404, "{\"returnValue\":false,\"errorText\":\"not found\"}" },
            { "/img/nothex", 404, "{\"returnValue\":false,\"errorText\":\"not found\"}" },
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            char url[128];
            snprintf(url, sizeof url, "http://127.0.0.1:%d%s", port, cases[i].path);
            HttpClientReq req = { .url = url, .timeout_ms = 2000 };
            HttpClientResp r;
            CHECK(http_fetch(&req, NULL, &r) == 0 && r.status == cases[i].status &&
                  r.body && strcmp(r.body, cases[i].body) == 0,
                  "case %zu: %d %s", i, r.status, r.body ? r.body : r.error);
            http_client_resp_free(&r);
        }
    }

    /* the launcher hangs up before the server's answer: its fallback still comes into the cache */
    {
        char fb_key[17], fb_kept[320];
        images_key(gone_fb, NULL, fb_key);
        snprintf(fb_kept, sizeof fb_kept, "%s/%s", cache_dir, fb_key);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sa = { 0 };
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)port);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0, "connect slow-404");
        char req[128];
        snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", p_gone);
        send_all(fd, req, strlen(req));
        usleep(30000);
        close(fd);
        for (int i = 0; i < 40 && !file_exists(fb_kept); i++) usleep(25000);
        CHECK(file_exists(fb_kept), "the fallback is kept for next time");
    }

    /* two ask for one picture at once: each gets all of it, and one whole copy is kept */
    {
        char kept[320];
        snprintf(kept, sizeof kept, "%s/%s", cache_dir, p_twice + 5);
        Ask a = { 0 }, b = { 0 };
        snprintf(a.url, sizeof a.url, "http://127.0.0.1:%d%s", port, p_twice);
        snprintf(b.url, sizeof b.url, "%s", a.url);
        pthread_t ta, tb;
        pthread_create(&ta, NULL, ask_fn, &a);
        pthread_create(&tb, NULL, ask_fn, &b);
        pthread_join(ta, NULL);
        pthread_join(tb, NULL);
        CHECK(a.ok && b.ok, "both got the picture (%d %d)", a.ok, b.ok);
        usleep(100000);
        size_t len = 0;
        char *data = read_file_all(kept, 1024, &len);
        CHECK(data && len == 4 && !has_part_files(cache_dir), "one whole copy kept (%zu)", len);
        free(data);
    }

    /* 8. Client hangup with cache -> still finishes into cache */
    {
        char kept[320];
        snprintf(kept, sizeof kept, "%s/%s", cache_dir, p_slow + 5);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sa = { 0 };
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)port);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0, "connect slow-complete");
        char req[128];
        snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", p_slow);
        send_all(fd, req, strlen(req));
        char tmp[64];
        (void)recv(fd, tmp, sizeof tmp, 0);
        close(fd); /* hang up mid-download */
        for (int i = 0; i < 40 && !file_exists(kept); i++) usleep(25000);
        CHECK(file_exists(kept), "client hangup with cache still finished caching");
    }

    loop_stop(loop);
    pthread_join(tid, NULL);
    http_server_stop(srv);
    work_pool_free(work);
    images_free(im);
    loop_free(loop);
    unsetenv("HOMEPLUS_PREVIEW_HTTPS");

    /* 9. Strict SSRF (no PREVIEW_ART exception) + no-cache hangup aborts upstream + LRU eviction + disk trim */
    {
        setenv("HOMEPLUS_PREVIEW_ART_STRICT", "1", 1);
        char blocker[256];
        snprintf(blocker, sizeof blocker, "%s/not-a-dir", dir);
        write_file_atomic(blocker, "", 0, 0600);

        Loop *l2 = loop_new();
        WorkPool *w2 = work_pool_new(l2, 2);
        ImagesOpts o2 = {
            .cache_dir = blocker, /* regular file -> no cache! */
            .max_entries = 3,
            .timeout_ms = 2000,
            .deadline_ms = 10000
        };
        Images *im2 = images_new(l2, w2, &o2);
        HttpServer *s2 = http_server_start(l2, "127.0.0.1", 0, img_http_handler, im2);
        int p2 = http_server_port(s2);

        /* Register 4 entries with max_entries=3 -> first gets evicted */
        char k1[32], k2[32], k3[32], k4[32], ku[160];
        snprintf(ku, sizeof ku, "http://127.0.0.1:%d/x", art.port);            images_register(im2, ku, NULL, k1, sizeof k1);
        snprintf(ku, sizeof ku, "http://[::ffff:0.0.0.0]:%d/x", art.port);     images_register(im2, ku, NULL, k2, sizeof k2);
        snprintf(ku, sizeof ku, "http://127.0.0.1:%d/ok", art.port);           images_register(im2, ku, NULL, k3, sizeof k3);
        /* Note: allow_initial_local requires strict unset for endless test below */
        snprintf(ku, sizeof ku, "%s/endless", base);                            images_register(im2, ku, NULL, k4, sizeof k4);

        pthread_t t2;
        pthread_create(&t2, NULL, loop_thread_fn, l2);

        /* k1 evicted -> 404 */
        char url[128];
        HttpClientResp r;
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", p2, k1);
        HttpClientReq r1 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&r1, NULL, &r) == 0 && r.status == 404, "evicted LRU key -> 404 (got %d)", r.status);
        http_client_resp_free(&r);

        /* k2 ([::ffff:0.0.0.0]) and k3 (127.0.0.1) refused with 404 when strict, /x never hit */
        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", p2, k2);
        HttpClientReq r2 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&r2, NULL, &r) == 0 && r.status == 404, "[::ffff:0.0.0.0] refused 404 (got %d)", r.status);
        http_client_resp_free(&r);

        snprintf(url, sizeof url, "http://127.0.0.1:%d%s", p2, k3);
        HttpClientReq r3 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&r3, NULL, &r) == 0 && r.status == 404, "127.0.0.1 refused 404 (got %d)", r.status);
        http_client_resp_free(&r);
        CHECK(atomic_load(&art.x_hits) == 0, "strict SSRF never touched /x");

        /* Unset strict so /endless connects; hang up client with no cache -> upstream aborted promptly */
        unsetenv("HOMEPLUS_PREVIEW_ART_STRICT");
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sa = { 0 };
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)p2);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0, "connect endless");
        char req[128];
        snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", k4);
        send_all(fd, req, strlen(req));
        char tmp[64];
        (void)recv(fd, tmp, sizeof tmp, 0);
        close(fd);
        for (int i = 0; i < 40 && !atomic_load(&art.endless_hungup); i++) usleep(25000);
        CHECK(atomic_load(&art.endless_hungup) == 1, "no-cache client hangup aborted upstream endless stream");

        loop_stop(l2);
        pthread_join(t2, NULL);
        http_server_stop(s2);
        work_pool_free(w2);
        images_free(im2);
        loop_free(l2);
    }

    /* 10. Disk cache LRU eviction by mtime */
    {
        char trim_dir[256];
        snprintf(trim_dir, sizeof trim_dir, "%s/trim", dir);
        mkdir_p(trim_dir, 0700);

        char f1[300], f2[300], f3[300];
        snprintf(f1, sizeof f1, "%s/0000000000000001", trim_dir);
        snprintf(f2, sizeof f2, "%s/0000000000000002", trim_dir);
        snprintf(f3, sizeof f3, "%s/0000000000000003", trim_dir);
        char data[500];
        memset(data, 'a', sizeof data);
        write_file_atomic(f1, data, 500, 0600);
        write_file_atomic(f2, data, 500, 0600);
        write_file_atomic(f3, data, 500, 0600);
        struct timeval tv1[2] = { { 1000, 0 }, { 1000, 0 } };
        struct timeval tv2[2] = { { 2000, 0 }, { 2000, 0 } };
        struct timeval tv3[2] = { { 3000, 0 }, { 3000, 0 } };
        utimes(f1, tv1);
        utimes(f2, tv2);
        utimes(f3, tv3);
        char left[300]; /* a part a power cut left is counted, and goes with the oldest */
        snprintf(left, sizeof left, "%s/0000000000000004.1.part", trim_dir);
        write_file_atomic(left, data, 500, 0600);
        utimes(left, tv1);

        Loop *l3 = loop_new();
        WorkPool *w3 = work_pool_new(l3, 1);
        ImagesOpts o3 = { .cache_dir = trim_dir, .cache_max_bytes = 1000 }; /* total=1500 -> trim to <=800 */
        Images *im3 = images_new(l3, w3, &o3);
        images_trim_now(im3);
        CHECK(!file_exists(f1) && !file_exists(f2) && !file_exists(left) && file_exists(f3),
              "LRU disk trim removed oldest f1/f2 and the part, and kept newest f3");
        work_pool_free(w3);
        images_free(im3);
        loop_free(l3);
    }

    unsetenv("HOMEPLUS_PREVIEW_ART");
    unsetenv("HOMEPLUS_PREVIEW_ART_STRICT");
    art_stop(&art);
    rm_rf(dir);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_images_proxy_and_cache();
    http_client_global_cleanup();
    printf(failures ? "images_test: %d failed\n" : "images_test: all passed\n", failures);
    return failures ? 1 : 0;
}
