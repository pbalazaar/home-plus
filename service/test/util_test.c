/* Unit tests for service/src/util.c and service/src/callers.c */
#include "callers.h"
#include "util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <openssl/evp.h>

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

static void test_text(void)
{
    CHECK(contains_ci("Audio Guidance is OFF", "guidance is off") && contains_ci("abc", "C"), "in any case");
    CHECK(!contains_ci("abc", "abcd") && !contains_ci("", "a") && !contains_ci("abc", "") && !contains_ci(NULL, "a") &&
          !contains_ci("abc", NULL), "not there");
    CHECK(ends_with("abc", "bc") && ends_with("abc", "") && !ends_with("bc", "abc") && !ends_with("abc", "ab"), "ends_with");
    CHECK(has_token_ci("keep-alive, Upgrade", "upgrade") && has_token_ci("close", "close") && has_token_ci(" ,,\tClose ,x", "close"), "a token");
    CHECK(!has_token_ci("closed", "close") && !has_token_ci("not close", "close") && !has_token_ci("", "close") &&
          !has_token_ci(NULL, "close") && !has_token_ci(", ,", ""), "no such token");
    CHECK(is_word_or_dash('a') && is_word_or_dash('Z') && is_word_or_dash('0') && is_word_or_dash('_') && is_word_or_dash('-') &&
          !is_word_or_dash('.') && !is_word_or_dash('\0') && !is_word_or_dash('\xC3'), "is_word_or_dash");
    CHECK(hex_digit('0') == 0 && hex_digit('f') == 15 && hex_digit('A') == 10 && hex_digit('g') < 0 && hex_digit('\0') < 0, "hex_digit");
    char s[] = "http://a//", all[] = "//";
    strip_slashes(s);
    strip_slashes(all);
    CHECK(!strcmp(s, "http://a") && !strcmp(all, ""), "'%s' '%s'", s, all);
}

/* "scheme://[userinfo@]host[:port]path[?query]" as url_parse() read it, or "" if it wasn't an address */
static const char *parsed(const char *url)
{
    static char out[3 * URL_MAX];
    static ParsedUrl u;
    char host[URL_HOST_MAX];
    if (url_parse(url, &u) != 0) return "";
    url_host_port(&u, host);
    snprintf(out, sizeof out, "%s://%s%s%s%s%s%s", u.scheme, u.userinfo, u.userinfo[0] ? "@" : "", host, u.path,
             u.query[0] ? "?" : "", u.query);
    return out;
}

static void test_urls(void)
{
    static ParsedUrl u;
    CHECK(url_parse("https://API.Example.COM:8443/p/q?x=1&y=2#frag", &u) == 0, "parse https");
    CHECK(!strcmp(u.scheme, "https") && !strcmp(u.host, "api.example.com") && u.port == 8443, "scheme, host and port");
    CHECK(!strcmp(u.path, "/p/q") && !strcmp(u.query, "x=1&y=2") && !u.userinfo[0], "path and query");
    CHECK(url_effective_port(&u) == 8443, "its own port");
    CHECK(url_parse("http://u%40s:p%3Aw@[::1]:8090/", &u) == 0, "parse ipv6+userinfo");
    CHECK(!strcmp(u.host, "::1") && u.port == 8090 && !strcmp(u.userinfo, "u%40s:p%3Aw"), "ipv6 host '%s'", u.host);
    CHECK(url_parse("https://example.com", &u) == 0 && url_effective_port(&u) == 443 && !u.port, "the scheme's port");
    CHECK(url_parse("http://example.com:80", &u) == 0 && url_effective_port(&u) == 80 && !u.port, "the same, given");

    /* as a browser reads them; "" is no address */
    static const struct { const char *url, *want; } cases[] = {
        { "https://example.com", "https://example.com/" },
        { "  HTTP://Example.com:80/a b\t\r\n/c  ", "http://example.com/a%20b/c" },
        { "http:\\\\example.com\\a\\b?c\\d", "http://example.com/a/b?c\\d" },
        { "http:example.com/x", "http://example.com/x" },
        { "http://example.com?q", "http://example.com/?q" },
        { "http://example.com/?#x", "http://example.com/" },
        { "http://example.com:/x", "http://example.com/x" },
        { "http://a@b@example.com/", "http://a@b@example.com/" }, /* (the last "@" ends the name) */
        { "http://:@example.com/", "http://example.com/" },
        { "http://example.com/a/./b/../c/%2e%2E/d/.", "http://example.com/a/d/" },
        { "http://example.com/../../a//b/..", "http://example.com/a//" },
        { "http://example.com/...", "http://example.com/..." },
        { "http://example.com/caf\xC3\xA9 {x}\"<>`^|[]?caf\xC3\xA9 {x}\"<>`^|[]'#\xC3\xA9",
          "http://example.com/caf%C3%A9%20%7Bx%7D%22%3C%3E%60%5E|[]?caf%C3%A9%20{x}%22%3C%3E`^|[]%27" },
        { "http://example.com/%zz%", "http://example.com/%zz%" },
        { "", "" }, { "not a url", "" }, { "ftp://example.com/x", "" }, { "//example.com/x", "" }, { "http://", "" },
        { "http://[::1/x", "" }, { "http://[::1]x/", "" }, { "http://[localhost]/", "" }, { "http://[::1%25lo0]/", "" },
        { "http://example.com:99999/", "" }, { "http://example.com:8o/", "" }, { "http://:80/", "" },
        { "http://ex ample.com/", "" }, { "http://%6cocalhost/", "" }, { "http://a|b/", "" }, { "http://a]/", "" }, { "http://user@/", "" },
        { "http://caf\xC3\xA9.example/", "" }, { "http://\x80/", "" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const char *got = parsed(cases[i].url);
        CHECK(!strcmp(got, cases[i].want), "'%s': '%s', not '%s'", cases[i].url, got, cases[i].want);
    }

    /* too long is refused, not cut */
    char *longest = malloc(URL_MAX + 64);
    memcpy(longest, "http://a/", 9);
    memset(longest + 9, 'x', URL_MAX);
    longest[9 + URL_MAX - 2] = '\0';
    CHECK(url_parse(longest, &u) == 0 && strlen(u.path) == URL_MAX - 1, "as long as one may be");
    longest[9 + URL_MAX - 2] = 'x';
    longest[9 + URL_MAX - 1] = '\0';
    CHECK(url_parse(longest, &u) < 0, "longer");
    longest[9] = '?';
    longest[9 + URL_MAX - 1] = longest[9 + URL_MAX] = 'x';
    longest[9 + URL_MAX + 1] = '\0';
    CHECK(url_parse(longest, &u) < 0, "a longer query");
    free(longest);

    static const struct { const char *base, *ref, *want; } refs[] = {
        { "https://a.example/dir/sub/page?k=1", "../img.jpg", "https://a.example/dir/img.jpg" },
        { "https://a.example/dir/page", "/abs/x?q=2#h", "https://a.example/abs/x?q=2" },
        { "https://a.example/dir/page", " img\t.jpg\n", "https://a.example/dir/img.jpg" },
        { "https://a.example/dir/", "//cdn.example/a.png", "https://cdn.example/a.png" },
        { "https://a.example/dir/", "\\\\cdn.example\\a.png", "https://cdn.example/a.png" },
        { "http://[::1]:8080/a/b", "/c", "http://[::1]:8080/c" },
        { "http://me:pw@a.example/b?c", "?d", "http://me:pw@a.example/b?d" },
        { "http://a.example/b?c#d", "#e", "http://a.example/b?c" },
        { "http://a.example/b?c#d", "", "http://a.example/b?c" },
        { "http://a.example/b", "HTTPS://Other.example:443", "https://other.example/" },
        { "http://a.example/b", "x:y/z", "" }, /* (a scheme, though no address of ours: no path of base's) */
        { "http://a.example/b", "http://[broken/", "" },
        { "http://a.example/b", "ftp://a.example/", "" },
        { "not a url", "/x", "" },
    };
    char out[512];
    for (size_t i = 0; i < sizeof refs / sizeof *refs; i++) {
        if (url_resolve(refs[i].base, refs[i].ref, out, sizeof out) != 0) out[0] = '\0';
        CHECK(!strcmp(out, refs[i].want), "'%s' on '%s': '%s'", refs[i].ref, refs[i].base, out);
    }
    CHECK(url_resolve("http://a.example/", "/123456", out, 23) < 0, "no room");
    CHECK(url_resolve("http://a.example/", "/123456", out, 24) == 0 && !strcmp(out, "http://a.example/123456"), "just enough");

    char *enc = url_encode("tt0903747:2:5 a/b?&=+#%-_.!~*'()\xC3\xA9");
    CHECK(enc && !strcmp(enc, "tt0903747%3A2%3A5%20a%2Fb%3F%26%3D%2B%23%25-_.!~*'()%C3%A9"), "url_encode: %s", enc ? enc : "null");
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
    /* One that can't be made ends the program: made up, it could be another's */
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        EVP_set_default_properties(NULL, "fips=yes"); /* (OpenSSL finds no SHA-1 then: FIPS's isn't linked in) */
        sha1_hex("abc", 3, sha);
        _exit(0);
    }
    int ended = 0;
    CHECK(pid > 0 && waitpid(pid, &ended, 0) == pid && WIFSIGNALED(ended) && WTERMSIG(ended) == SIGABRT, "sha1 of nothing it knows: %d", ended);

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
    /* Which addresses are this TV's own */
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

    /* Only luna-send and Home+ itself are trusted callers */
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

/* rm_rf() and mkdir_p(): links are removed, not followed, and what can't be removed is an error */
static void test_sockets(void)
{
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t len = sizeof at;
    int server = sock_new(AF_INET, SOCK_STREAM, 0), one = sock_new(AF_INET, SOCK_STREAM, 0);
    CHECK(bind(server, (struct sockaddr *)&at, sizeof at) == 0 && listen(server, 1) == 0 &&
          getsockname(server, (struct sockaddr *)&at, &len) == 0 && connect(one, (struct sockaddr *)&at, len) == 0, "connected");
    int other = sock_accept(server);
    CHECK(other >= 0 && fcntl(server, F_GETFD) & fcntl(one, F_GETFD) & fcntl(other, F_GETFD) & FD_CLOEXEC,
          "no program that's started gets one");
    close(other);
    close(one);
    CHECK(sock_setup(server) == 0 && sock_accept(server) == -1 && errno == EAGAIN, "no one there, and no wait");
    close(server);
}

static void test_remove_and_mkdir(void)
{
    char dir[] = "/tmp/homeplus-remove-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char regular[128], missing[128], tree[128], nested[128], plain[128], below[128], data[160];
    char outside[128], keep[160], inner_link[160], absent[128], dangling[128], linked[128];
    snprintf(regular, sizeof regular, "%s/regular", dir);
    snprintf(missing, sizeof missing, "%s/missing-tree/file", dir);
    snprintf(tree, sizeof tree, "%s/tree", dir);
    snprintf(nested, sizeof nested, "%s/tree/nested", dir);
    snprintf(data, sizeof data, "%s/data", nested);
    snprintf(plain, sizeof plain, "%s/plain", dir);
    snprintf(below, sizeof below, "%s/plain/below", dir);
    snprintf(outside, sizeof outside, "%s/outside", dir);
    snprintf(keep, sizeof keep, "%s/keep", outside);
    snprintf(inner_link, sizeof inner_link, "%s/link", tree);
    snprintf(absent, sizeof absent, "%s/absent", dir);
    snprintf(dangling, sizeof dangling, "%s/dangling", dir);
    snprintf(linked, sizeof linked, "%s/linked-tree", dir);
    struct stat st;

    /* a file goes, and what isn't there is no error */
    CHECK(write_file_atomic(regular, "remove this", 11, 0600) == 0, "a file to remove");
    CHECK(rm_rf(regular) == 0 && lstat(regular, &st) < 0 && errno == ENOENT, "a file is removed");
    CHECK(rm_rf(regular) == 0 && rm_rf(missing) == 0, "a missing file or tree is fine");

    /* a folder that's there is fine, a file in the way isn't */
    CHECK(mkdir_p(nested, 0755) == 0 && mkdir_p(nested, 0755) == 0, "mkdir_p, and again");
    CHECK(write_file_atomic(plain, "", 0, 0600) == 0, "a plain file");
    CHECK(mkdir_p(plain, 0755) != 0, "mkdir_p on a file fails");
    CHECK(mkdir_p(below, 0755) != 0, "mkdir_p under a file fails");

    /* a link is removed itself, and what it points to stays */
    CHECK(write_file_atomic(data, "remove this too", 15, 0600) == 0, "a file in the tree");
    CHECK(mkdir_p(outside, 0755) == 0 && write_file_atomic(keep, "keep this", 9, 0600) == 0, "a folder outside it");
    CHECK(symlink(outside, inner_link) == 0 && symlink(absent, dangling) == 0 && symlink(outside, linked) == 0, "links");
    CHECK(rm_rf(dangling) == 0 && lstat(dangling, &st) < 0 && errno == ENOENT, "a dangling link is removed");
    CHECK(rm_rf(linked) == 0 && lstat(linked, &st) < 0 && errno == ENOENT, "a link to a folder is removed as a link");
    char *kept = read_file_all(keep, 1024, NULL);
    CHECK(kept && !strcmp(kept, "keep this"), "what it points to stays");
    free(kept);
    CHECK(rm_rf(tree) == 0 && lstat(tree, &st) < 0 && errno == ENOENT, "a tree is removed");
    kept = read_file_all(keep, 1024, NULL);
    CHECK(kept && !strcmp(kept, "keep this"), "a link inside it doesn't take what it points to");
    free(kept);

    /* a folder that can't be emptied: an error, and its file stays (root can empty any folder) */
    if (getuid() != 0) {
        char locked[128], held[160];
        snprintf(locked, sizeof locked, "%s/locked", dir);
        snprintf(held, sizeof held, "%s/keep", locked);
        CHECK(mkdir_p(locked, 0700) == 0 && write_file_atomic(held, "permission denied", 17, 0600) == 0 &&
              chmod(locked, 0500) == 0, "a locked folder");
        CHECK(rm_rf(dir) != 0 && errno == EACCES, "rm_rf says it couldn't, and why, and comes back");
        kept = read_file_all(held, 1024, NULL);
        CHECK(kept && !strcmp(kept, "permission denied"), "the file is still there");
        free(kept);
        CHECK(chmod(locked, 0700) == 0, "unlocked");
    }
    CHECK(rm_rf(dir) == 0, "cleanup");
}

static void test_fs_tmp_log_config(void)
{
    char dir[] = "/tmp/homeplus-util-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");

    /* mkdir_p + rm_rf with symlink-to-dir safety */
    char victim[256], nested[256], linkp[256], vfile[sizeof victim + 16];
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
    CHECK(unlink(fifo) == 0 && mkfifo(fifo, 0600) == 0, "mkfifo again");
    CHECK(!read_file_all(fifo, 0, NULL) && errno == EINVAL, "a pipe isn't read (nor waited for)");

    /* a file at its limit, past it, empty, and one bigger than a read */
    size_t len = 99;
    char *all = NULL, big[100001];
    memset(big, 'b', sizeof big - 1);
    big[0] = 'a', big[sizeof big - 2] = 'z', big[sizeof big - 1] = '\0';
    CHECK(write_file_atomic(vfile, "12345678", 8, 0600) == 0 && (all = read_file_all(vfile, 8, &len)) && len == 8 && !strcmp(all, "12345678"), "as long as it may be");
    free(all), all = NULL;
    CHECK(!read_file_all(vfile, 7, &len) && errno == EFBIG && len == 0, "a byte longer");
    CHECK(write_file_atomic(vfile, "", 0, 0600) == 0 && (all = read_file_all(vfile, 8, &len)) && len == 0 && !*all, "empty");
    free(all), all = NULL;
    CHECK(write_file_atomic(vfile, big, sizeof big - 1, 0600) == 0 && (all = read_file_all(vfile, 0, &len)) && len == sizeof big - 1 && !strcmp(all, big), "a big one");
    free(all), all = NULL;
#ifdef __linux__
    CHECK((all = read_file_all("/proc/self/smaps", 0, &len)) && len > 8192 && strlen(all) == len, "one whose size says 0: %zu", len);
    free(all), all = NULL;
#endif
    CHECK(!read_file_all(dir, 0, NULL) && errno == EISDIR, "nor a folder");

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

    /* ...one that's there, but can't be read (here it's too big), isn't written over; a broken one is kept aside */
    CHECK(truncate(config_file_path(), 5 * 1024 * 1024) == 0, "a big config.json");
    cfg = config_read();
    CHECK(cJSON_IsObject(cfg) && cJSON_GetArraySize(cfg) == 0, "it can't be read");
    cJSON_AddStringToObject(cfg, "hello", "again");
    CHECK(config_write(cfg) == -1 && errno == EFBIG, "so it isn't written");
    CHECK(stat(config_file_path(), &st) == 0 && st.st_size == 5 * 1024 * 1024, "and is left as it is");
    cJSON_Delete(cfg);
    CHECK(truncate(config_file_path(), 10) == 0, "a broken one");
    cfg = config_read();
    CHECK(cJSON_IsObject(cfg) && cJSON_GetArraySize(cfg) == 0 && config_write(cfg) == 0, "a new one takes its place");
    cJSON_Delete(cfg);
    char aside[300];
    snprintf(aside, sizeof aside, "%s.damaged", config_file_path());
    CHECK(stat(aside, &st) == 0 && st.st_size == 10 && (st.st_mode & 0777) == 0600, "and it's kept, for its owner alone");
    /* ...each under a name of its own, five at most: then the last one stays, and isn't written over */
    static const char *const broken[] = { "[]", "{\"a\":", "\"text\"", "", "{\"plex\"" };
    for (int i = 0; i < 5; i++) {
        CHECK(write_file_atomic(config_file_path(), broken[i], strlen(broken[i]), 0644) == 0, "another broken one");
        cfg = config_read();
        CHECK(cJSON_IsObject(cfg) && cJSON_GetArraySize(cfg) == 0, "it's taken for none");
        CHECK(config_write(cfg) == (i < 4 ? 0 : -1), "broken file %d", i + 2);
        cJSON_Delete(cfg);
        snprintf(aside, sizeof aside, "%s.damaged-%d", config_file_path(), i + 2);
        CHECK((stat(aside, &st) == 0) == (i < 4) && (i == 4 || (size_t)st.st_size == strlen(broken[i])), "kept as it was");
    }
    CHECK(stat(config_file_path(), &st) == 0 && (size_t)st.st_size == strlen(broken[4]), "the one there's no name for stays");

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
    char *argv_quiet[] = { "sh", "-c", "exec >/dev/null 2>&1; exec sleep 5", NULL };
    int64_t t0 = monotonic_ms();
    CHECK(run_exec_capture("sh", argv_quiet, 120, &out, &rc) < 0 && errno == ETIMEDOUT && monotonic_ms() - t0 < 2000,
          "exec timeout of one that has closed its output (%d ms)", (int)(monotonic_ms() - t0));
    /* What's ignored here isn't in what's started */
    signal(SIGPIPE, SIG_IGN);
    char *argv_pipe[] = { "sh", "-c", "kill -PIPE $$; echo still here", NULL };
    CHECK(run_exec_capture("sh", argv_pipe, 2000, &out, &rc) == 0 && rc == 128 + SIGPIPE && !*out, "a signal as new: %d %s", rc, out);
    free(out);
    /* With SIGCHLD ignored nobody can say how it ended: that's no success */
    signal(SIGCHLD, SIG_IGN);
    CHECK(run_exec_capture("sh", argv_ok, 2000, &out, &rc) < 0 && rc == -1 && !out, "not known how it ended: %d", rc);
    signal(SIGCHLD, SIG_DFL);

    CHECK(rm_rf(dir) == 0, "cleanup temp dir");
}

int main(void)
{
    test_strbuf();
    test_text();
    test_urls();
    test_crypto_encoding();
    test_stable_sort();
    test_on_this_tv_and_callers();
    test_sockets();
    test_remove_and_mkdir();
    test_fs_tmp_log_config();
    if (failures) {
        printf("util_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("util_test: ok\n");
    return 0;
}
