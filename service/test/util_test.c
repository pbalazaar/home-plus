/* Unit tests for service/src/util.c and service/src/callers.c */
#include "callers.h"
#include "util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

static void test_strbuf(void)
{
    StrBuf sb;
    sb_init(&sb);
    CHECK(sb_puts(&sb, "hello") == 0, "sb_puts");
    CHECK(sb_putc(&sb, ' ') == 0, "sb_putc");
    CHECK(sb_printf(&sb, "%s=%d", "x", 42) == 0, "sb_printf");
    CHECK(sb.len == 10 && !strcmp(sb.data, "hello x=42"), "sb content: '%s'", sb.data);
    for (int i = 0; i < 200; i++) CHECK(sb_putc(&sb, 'a') == 0, "sb grow");
    CHECK(sb.len == 210, "sb len after grow");
    sb_clear(&sb);
    CHECK(sb.len == 0 && sb.data[0] == '\0', "sb clear");
    char *empty = sb_take(&sb);
    CHECK(empty && !strcmp(empty, ""), "sb_take empty");
    free(empty);
    sb_free(&sb);
}

static void test_urls(void)
{
    ParsedUrl u;
    CHECK(url_parse("https://API.Example.COM:8443/p/q?x=1&y=2#frag", &u) == 0, "parse https");
    CHECK(!strcmp(u.scheme, "https"), "scheme");
    CHECK(!strcmp(u.host, "api.example.com"), "host lower");
    CHECK(u.port == 8443 && url_effective_port(&u) == 8443, "port");
    CHECK(!strcmp(u.path, "/p/q"), "path");
    CHECK(!strcmp(u.query, "x=1&y=2"), "query");
    CHECK(!strcmp(u.raw_path, "/p/q?x=1&y=2"), "raw_path");

    CHECK(url_parse("http://u%40s:p%3Aw@[::1]:8090/", &u) == 0, "parse ipv6+userinfo");
    CHECK(!strcmp(u.host, "::1"), "ipv6 stripped: '%s'", u.host);
    CHECK(u.port == 8090, "ipv6 port");
    CHECK(!strcmp(u.userinfo, "u%40s:p%3Aw"), "userinfo");
    CHECK(!strcmp(u.raw_path, "/"), "root path");

    CHECK(url_parse("https://example.com", &u) == 0, "no trailing slash");
    CHECK(url_effective_port(&u) == 443 && !strcmp(u.path, "/"), "default port & path");

    CHECK(url_parse("not a url", &u) < 0, "reject bad url");
    CHECK(url_parse("http://[::1/x", &u) < 0, "reject unclosed ipv6");
    CHECK(url_parse("http://example.com:99999/", &u) < 0, "reject huge port");

    char out[512];
    CHECK(url_resolve("https://a.example/dir/sub/page?k=1", "../img.jpg", out, sizeof out) == 0, "resolve rel");
    CHECK(!strcmp(out, "https://a.example/dir/img.jpg"), "resolved: %s", out);
    CHECK(url_resolve("https://a.example/dir/page", "/abs/x?q=2#h", out, sizeof out) == 0, "resolve root");
    CHECK(!strcmp(out, "https://a.example/abs/x?q=2"), "resolved root: %s", out);
    CHECK(url_resolve("https://a.example/dir/", "//cdn.example/a.png", out, sizeof out) == 0, "resolve scheme-rel");
    CHECK(!strcmp(out, "https://cdn.example/a.png"), "resolved scheme-rel: %s", out);
    CHECK(url_resolve("http://[::1]:8080/a/b", "/c", out, sizeof out) == 0, "resolve ipv6");
    CHECK(!strcmp(out, "http://[::1]:8080/c"), "resolved ipv6: %s", out);

    char *enc = url_encode("tt0903747:2:5 a/b");
    CHECK(enc && !strcmp(enc, "tt0903747%3A2%3A5%20a%2Fb"), "url_encode: %s", enc ? enc : "null");
    free(enc);
    char *encc = url_encode_keep_colon("tt0903747:2:5 a");
    CHECK(encc && !strcmp(encc, "tt0903747:2:5%20a"), "url_encode_keep_colon: %s", encc ? encc : "null");
    free(encc);

    char *dec = url_decode("hello+world%21%2F", 1);
    CHECK(dec && !strcmp(dec, "hello world!/"), "url_decode plus");
    free(dec);
    char *dec2 = url_decode("a+b%20c", 0);
    CHECK(dec2 && !strcmp(dec2, "a+b c"), "url_decode no-plus");
    free(dec2);
    CHECK(url_decode("bad%2", 0) == NULL, "reject short pct");
    CHECK(url_decode("bad%ZZ", 0) == NULL, "reject bad hex");
}

static void test_crypto_encoding(void)
{
    char sha[41];
    sha1_hex("", 0, sha);
    CHECK(!strcmp(sha, "da39a3ee5e6b4b0d3255bfef95601890afd80709"), "sha1 empty: %s", sha);
    sha1_hex("abc", 3, sha);
    CHECK(!strcmp(sha, "a9993e364706816aba3e25717850c26c9cd0d89d"), "sha1 abc: %s", sha);

    /* RFC 6455 WebSocket accept vector */
    const char *ws_in = "dGhlIHNhbXBsZSBub25jZQ==258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char dig[20];
    sha1_bytes(ws_in, strlen(ws_in), dig);
    char *b64 = base64_encode(dig, 20);
    CHECK(b64 && !strcmp(b64, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), "ws accept b64: %s", b64 ? b64 : "null");
    unsigned char raw[32];
    size_t rlen = 0;
    CHECK(base64_decode(b64, raw, sizeof raw, &rlen) == 0 && rlen == 20 && memcmp(raw, dig, 20) == 0, "b64 roundtrip");
    free(b64);

    char hex1[49], hex2[49];
    CHECK(random_hex(hex1, 24) == 0 && strlen(hex1) == 48, "random_hex 1");
    CHECK(random_hex(hex2, 24) == 0 && strlen(hex2) == 48, "random_hex 2");
    CHECK(strcmp(hex1, hex2) != 0, "random_hex differs");

    CHECK(const_time_eq("abc", 3, "abc", 3) == 1, "const_time_eq match");
    CHECK(const_time_eq("abc", 3, "abd", 3) == 0, "const_time_eq diff");
    CHECK(const_time_eq("abc", 3, "ab", 2) == 0, "const_time_eq len");
}

typedef struct { int key, seq; } Pair;
static int cmp_pair(const void *a, const void *b)
{
    return ((const Pair *)a)->key - ((const Pair *)b)->key;
}

static void test_stable_sort(void)
{
    Pair items[32];
    for (int i = 0; i < 32; i++) {
        items[i].key = (31 - i) % 4;
        items[i].seq = i;
    }
    stable_sort(items, 32, sizeof items[0], cmp_pair);
    for (int i = 1; i < 32; i++) {
        CHECK(items[i - 1].key <= items[i].key, "sorted order at %d", i);
        if (items[i - 1].key == items[i].key) {
            CHECK(items[i - 1].seq < items[i].seq, "stable tie order at %d", i);
        }
    }
}

static void test_on_this_tv_and_callers(void)
{
    /* Exact parity with test/net.test.js */
    const char *yes[] = {
        "localhost", "a.localhost", "127.0.0.1", "127.1", "0x7f.1", "0",
        "0.0.0.0", "[::]", "::", "[::1]", "::1", "[::ffff:127.0.0.1]",
        "[::ffff:7f00:1]", "[::ffff:0.0.0.0]", "[::ffff:0.1.2.3]",
        "[0:0:0:0:0:ffff:7f00:1]", "localhost."
    };
    for (size_t i = 0; i < sizeof yes / sizeof yes[0]; i++) {
        CHECK(on_this_tv(yes[i]) == 1, "expected on_this_tv(%s) == 1", yes[i]);
    }
    const char *no[] = {
        "192.168.1.20", "10.0.0.1", "[::ffff:192.168.1.20]", "[::ffff:a00:1]",
        "[fe80::1]", "[2001:db8::1]", "image.tmdb.org", "localhost.example.com", ""
    };
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) {
        CHECK(on_this_tv(no[i]) == 0, "expected on_this_tv(%s) == 0", no[i]);
    }

    struct sockaddr_in sa4 = { 0 };
    sa4.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.5", &sa4.sin_addr);
    CHECK(on_this_tv_sockaddr((struct sockaddr *)&sa4) == 1, "sockaddr 127.0.0.5");
    inet_pton(AF_INET, "0.1.2.3", &sa4.sin_addr);
    CHECK(on_this_tv_sockaddr((struct sockaddr *)&sa4) == 1, "sockaddr 0.1.2.3");
    inet_pton(AF_INET, "192.168.1.5", &sa4.sin_addr);
    CHECK(on_this_tv_sockaddr((struct sockaddr *)&sa4) == 0, "sockaddr 192.168.1.5");

    struct sockaddr_in6 sa6 = { 0 };
    sa6.sin6_family = AF_INET6;
    inet_pton(AF_INET6, "::ffff:127.0.0.1", &sa6.sin6_addr);
    CHECK(on_this_tv_sockaddr((struct sockaddr *)&sa6) == 1, "sockaddr6 mapped loopback");
    inet_pton(AF_INET6, "::ffff:192.168.1.5", &sa6.sin6_addr);
    CHECK(on_this_tv_sockaddr((struct sockaddr *)&sa6) == 0, "sockaddr6 mapped lan");

    /* Callers parity with test/net.test.js */
    CHECK(callers_trusted("com.webos.lunasend-14802") == 1, "lunasend trusted");
    CHECK(callers_trusted("com.github.pbalazaar.homeplus") == 1, "own app trusted");
    const char *bad_callers[] = {
        "youtube.leanback.v4", "com.webos.app.browser", "com.webos.lunasendpub-12",
        "com.webos.lunasend-", "com.webos.lunasend-1 x", "", NULL
    };
    for (size_t i = 0; i < sizeof bad_callers / sizeof bad_callers[0]; i++) {
        CHECK(callers_trusted(bad_callers[i]) == 0, "untrusted caller #%zu", i);
    }
}

static void test_fs_tmp_log_config(void)
{
    char dir[] = "/tmp/homeplus-util-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");

    /* mkdir_p + rm_rf with symlink-to-dir safety */
    char victim[256], nested[256], linkp[256], vfile[256];
    snprintf(victim, sizeof victim, "%s/victim", dir);
    snprintf(vfile, sizeof vfile, "%s/keep.txt", victim);
    snprintf(nested, sizeof nested, "%s/a/b/c", dir);
    snprintf(linkp, sizeof linkp, "%s/a/b/link", dir);
    CHECK(mkdir_p(victim, 0755) == 0, "mkdir_p victim");
    CHECK(write_file_atomic(vfile, "safe", 4, 0600) == 0, "write victim");
    CHECK(mkdir_p(nested, 0755) == 0, "mkdir_p nested");
    CHECK(symlink(victim, linkp) == 0, "symlink");
    char root_a[256];
    snprintf(root_a, sizeof root_a, "%s/a", dir);
    CHECK(rm_rf(root_a) == 0, "rm_rf a");
    char *kept = read_file_all(vfile, 1024, NULL);
    CHECK(kept && !strcmp(kept, "safe"), "rm_rf did NOT follow symlink into victim");
    free(kept);

    /* tmp_* symlink & FIFO safety */
    char tpath[256];
    snprintf(tpath, sizeof tpath, "%s/safe.tmp", dir);
    CHECK(symlink(vfile, tpath) == 0, "tmp symlink trap");
    CHECK(tmp_has(tpath) == 0, "tmp_has rejects symlink");
    CHECK(tmp_read(tpath, 1024, NULL) == NULL, "tmp_read rejects symlink");
    CHECK(tmp_write(tpath, "mine", 4) == 0, "tmp_write replaces symlink");
    kept = read_file_all(vfile, 1024, NULL);
    CHECK(kept && !strcmp(kept, "safe"), "tmp_write left symlink target untouched");
    free(kept);
    char *mine = tmp_read(tpath, 1024, NULL);
    CHECK(mine && !strcmp(mine, "mine"), "tmp_read after replace");
    free(mine);
    struct stat st;
    CHECK(lstat(tpath, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600, "tmp mode 0600");

    /* tmp_append truncation past max */
    CHECK(tmp_append(tpath, "1234567890", 10, 8) == 0, "append past max");
    CHECK(tmp_append(tpath, "END", 3, 8) == 0, "append triggers truncate");
    mine = tmp_read(tpath, 1024, NULL);
    CHECK(mine && !strcmp(mine, "END"), "tmp_append truncated to '%s'", mine ? mine : "null");
    free(mine);

    /* FIFO trap: must not block! */
    char fifo[256];
    snprintf(fifo, sizeof fifo, "%s/trap.fifo", dir);
    CHECK(mkfifo(fifo, 0600) == 0, "mkfifo");
    CHECK(tmp_write(fifo, "ok", 2) == 0, "tmp_write replaces FIFO without blocking");
    CHECK(lstat(fifo, &st) == 0 && S_ISREG(st.st_mode), "fifo replaced by reg file");

    /* tmp_claim */
    char claimp[256];
    snprintf(claimp, sizeof claimp, "%s/claim", dir);
    CHECK(tmp_claim(claimp) == 1, "first claim succeeds");
    CHECK(tmp_claim(claimp) == 0, "second claim returns 0");

    /* log_init rotation + log_msg */
    char logp[256], log1[260];
    snprintf(logp, sizeof logp, "%s/svc.log", dir);
    snprintf(log1, sizeof log1, "%s.1", logp);
    CHECK(tmp_write(logp, "old-log\n", 8) == 0, "seed old log");
    log_init(logp);
    log_msg("image server listening on %d", 47823);
    char *prev = tmp_read(log1, 4096, NULL);
    CHECK(prev && !strcmp(prev, "old-log\n"), "log rotated to .1");
    free(prev);
    char *cur = tmp_read(logp, 4096, NULL);
    CHECK(cur && strstr(cur, "image server listening on 47823\n") != NULL, "log line written");
    free(cur);

    /* config_read / config_write */
    char cfgdir[256];
    snprintf(cfgdir, sizeof cfgdir, "%s/cfg", dir);
    setenv("HOMEPLUS_CONFIG_DIR", cfgdir, 1);
    config_reset_cache();
    cJSON *cfg = config_read();
    CHECK(cJSON_IsObject(cfg) && cJSON_GetArraySize(cfg) == 0, "empty initial config");
    cJSON_AddStringToObject(cfg, "hello", "world");
    CHECK(config_write(cfg) == 0, "config_write");
    cJSON_Delete(cfg);
    cfg = config_read();
    cJSON *h = cJSON_GetObjectItemCaseSensitive(cfg, "hello");
    CHECK(cJSON_IsString(h) && !strcmp(h->valuestring, "world"), "config roundtrip");
    cJSON_Delete(cfg);
    CHECK(stat(config_file_path(), &st) == 0 && (st.st_mode & 0777) == 0600, "config mode 0600");

    /* is_root mock seam */
    unsetenv("HOMEPLUS_LUNA_MOCK");
    setenv("HOMEPLUS_MOCK_UID", "0", 1);
    if (getuid() != 0) CHECK(is_root() == 0, "HOMEPLUS_MOCK_UID ignored without HOMEPLUS_LUNA_MOCK");
    setenv("HOMEPLUS_LUNA_MOCK", "127.0.0.1:12345", 1);
    CHECK(is_root() == 1, "HOMEPLUS_MOCK_UID=0 honored with HOMEPLUS_LUNA_MOCK");
    setenv("HOMEPLUS_MOCK_UID", "1000", 1);
    CHECK(is_root() == 0, "HOMEPLUS_MOCK_UID=1000 honored");
    unsetenv("HOMEPLUS_LUNA_MOCK");
    unsetenv("HOMEPLUS_MOCK_UID");

    /* run_exec_capture */
    char *out = NULL;
    int rc = -1;
    char *argv_ok[] = { "sh", "-c", "printf 'hi-out'", NULL };
    CHECK(run_exec_capture("sh", argv_ok, 2000, &out, &rc) == 0 && rc == 0 && out && !strcmp(out, "hi-out"), "exec capture");
    free(out);
    char *argv_slow[] = { "sh", "-c", "sleep 5", NULL };
    CHECK(run_exec_capture("sh", argv_slow, 120, &out, &rc) < 0 && errno == ETIMEDOUT, "exec timeout");

    CHECK(rm_rf(dir) == 0, "cleanup temp dir");
}

int main(void)
{
    test_strbuf();
    test_urls();
    test_crypto_encoding();
    test_stable_sort();
    test_on_this_tv_and_callers();
    test_fs_tmp_log_config();
    if (failures) {
        printf("util_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("util_test: ok\n");
    return 0;
}
