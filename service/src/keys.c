/* Home+ native service: ephemeral LAN HTTP keys & Emby sign-in page (service/keys.js parity). */
#include "keys.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_server.h"
#include "qr.h"
#include "util.h"

#define KEYS_DEFAULT_TTL_MS (10LL * 60 * 1000)
#define KEYS_CLOSE_SOON_MS  500
#define KEYS_MAX_BODY       8192

#define KEYS_EXTRA_HEADERS  "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"

typedef struct KeysNote {
    int ok;
    char *text;
} KeysNote;

typedef struct KeysFormData {
    char *tmdb_key;
    char *trakt_id;
    char *trakt_secret;
    char *youtube_id;
    char *youtube_secret;
    char *jellyfin_server;
    char *emby_server;
    char *emby_user;
    char *emby_password; /* untrimmed: spaces may be part of a password */
} KeysFormData;

typedef struct KeysWaiter {
    HttpReq *req; /* NULL if client disconnected before completion */
    char mine_secret[33];
    int for_emby;
    uint64_t suggest_gen;
    KeysFormData form;
    KeysPage *kp; /* NULL if KeysPage was freed while async callback was in flight */
    struct KeysWaiter *next;
} KeysWaiter;

typedef struct SuggestCtx {
    KeysPage *kp;
    uint64_t gen;
    struct SuggestCtx *next;
} SuggestCtx;

struct KeysPage {
    KeysOpts opts;
    HttpServer *server;
    char secret[33]; /* 16 random bytes as 32 lowercase hex chars */
    char url[256];
    int for_emby;
    int emby_suggest_done;
    uint64_t emby_suggest_gen;
    char emby_suggested[256];
    LoopTimerId timer;
    KeysWaiter *waiters;
    SuggestCtx *suggests;
};

/* ------------------------------------------------------------------ LAN IPv4 */

typedef struct {
    char name[64];
    char addr[INET_ADDRSTRLEN];
} IfEntry;

static int is_preferred_if(const char *name)
{
    return strncmp(name, "wlan", 4) == 0 || strncmp(name, "eth", 3) == 0 || strncmp(name, "en", 2) == 0;
}

static int cmp_if_entry(const void *a, const void *b)
{
    const IfEntry *ia = a, *ib = b;
    return is_preferred_if(ib->name) - is_preferred_if(ia->name);
}

static int lan_address(char *out, size_t cap)
{
    out[0] = '\0';
    struct ifaddrs *ifas = NULL;
    if (getifaddrs(&ifas) != 0 || !ifas) return -1;

    IfEntry list[64];
    size_t n = 0;
    for (struct ifaddrs *ifa = ifas; ifa && n < 64; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if (ifa->ifa_flags & IFF_LOOPBACK) continue;
        const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
        char ip[INET_ADDRSTRLEN];
        if (!inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof ip)) continue;
        snprintf(list[n].name, sizeof list[n].name, "%s", ifa->ifa_name ? ifa->ifa_name : "");
        snprintf(list[n].addr, sizeof list[n].addr, "%s", ip);
        n++;
    }
    freeifaddrs(ifas);
    if (n == 0) return -1;

    stable_sort(list, n, sizeof list[0], cmp_if_entry);
    snprintf(out, cap, "%s", list[0].addr);
    return 0;
}

/* ------------------------------------------------------------------ HTML helpers */

static void sb_append_esc(StrBuf *sb, const char *s)
{
    if (!s) return;
    for (const char *p = s; *p; p++) {
        switch (*p) {
        case '&':  sb_puts(sb, "&amp;");  break;
        case '<':  sb_puts(sb, "&lt;");   break;
        case '>':  sb_puts(sb, "&gt;");   break;
        case '"':  sb_puts(sb, "&quot;"); break;
        case '\'': sb_puts(sb, "&#39;");  break;
        default:   sb_putc(sb, *p);       break;
        }
    }
}

/* Escapes `text` first, then splices trusted HTML snippets into %s / %N$s (and %% -> %).
 * Matches service/keys.js links() so translations can never inject markup. */
static void sb_append_links(StrBuf *sb, const char *text, const char *const *parts, int nparts)
{
    StrBuf escaped;
    sb_init(&escaped);
    sb_append_esc(&escaped, text ? text : "");
    const char *s = escaped.data ? escaped.data : "";
    int next = 0;

    for (size_t i = 0; s[i];) {
        if (s[i] != '%') {
            sb_putc(sb, s[i++]);
            continue;
        }
        if (s[i + 1] == '%') {
            sb_putc(sb, '%');
            i += 2;
            continue;
        }
        if (s[i + 1] == 's') {
            if (next < nparts && parts[next]) sb_puts(sb, parts[next]);
            next++;
            i += 2;
            continue;
        }
        /* Numbered positional placeholder: %1$s .. %9$s */
        size_t j = i + 1;
        int num = 0;
        while (s[j] >= '0' && s[j] <= '9') {
            num = num * 10 + (s[j] - '0');
            j++;
        }
        if (j > i + 1 && s[j] == '$' && s[j + 1] == 's') {
            if (num >= 1 && num <= nparts && parts[num - 1]) sb_puts(sb, parts[num - 1]);
            i = j + 2;
            continue;
        }
        sb_putc(sb, s[i++]);
    }
    sb_free(&escaped);
}

static char *make_link_a(const char *href, const char *label_text)
{
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "<a href=\"");
    sb_puts(&sb, href);
    sb_puts(&sb, "\">");
    sb_append_esc(&sb, label_text);
    sb_puts(&sb, "</a>");
    return sb_take(&sb);
}

static const char *keys_jellyfin_url(const KeysPage *kp)
{
    const char *u = kp->opts.jellyfin_server_url ? kp->opts.jellyfin_server_url(kp->opts.ctx) : NULL;
    return u ? u : "";
}

static char *render_keys_form(const KeysPage *kp)
{
    int tmdb_set = kp->opts.tmdb_configured ? kp->opts.tmdb_configured(kp->opts.ctx) : 0;
    int trakt_set = kp->opts.trakt_configured ? kp->opts.trakt_configured(kp->opts.ctx) : 0;
    int yt_set = kp->opts.youtube_configured ? kp->opts.youtube_configured(kp->opts.ctx) : 0;
    const char *jf_url = keys_jellyfin_url(kp);
    int jf_set = jf_url[0] != '\0';

    const char *s_set = tr("set up");
    const char *s_not = tr("not set up");
    char *tmdb_a = make_link_a("https://www.themoviedb.org/settings/api", tr("Settings \xE2\x86\x92 API"));
    char *yt_a = make_link_a("https://console.cloud.google.com/", tr("Google Cloud console"));

    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "\n<form method=\"post\">\n  <h2>TMDB <span>");
    sb_append_esc(&sb, tmdb_set ? s_set : s_not);
    sb_puts(&sb, "</span></h2>\n  <p>");
    sb_append_esc(&sb, tr("What's popular on streaming apps."));
    sb_puts(&sb, "\n  ");
    {
        const char *p[] = { tmdb_a };
        sb_append_links(&sb,
            tr("Make a free account at themoviedb.org, then under %s copy the API key (or the API Read Access Token)."),
            p, 1);
    }
    sb_puts(&sb, "</p>\n  <label>");
    sb_append_esc(&sb, tr("API key or Read Access Token"));
    sb_puts(&sb, "<input name=\"tmdbKey\" autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n");

    sb_puts(&sb, "  <h2>Trakt <span>");
    sb_append_esc(&sb, trakt_set ? s_set : s_not);
    sb_puts(&sb, "</span></h2>\n  <p>");
    sb_append_esc(&sb, tr("Your Trakt progress in Continue Watching."));
    sb_puts(&sb, "\n  ");
    {
        const char *p[] = {
            "<a href=\"https://developer.trakt.tv/apps\">developer.trakt.tv/apps</a>",
            "<code>http://localhost</code>"
        };
        sb_append_links(&sb,
            tr("Create an app at %s with %s as its reply URI, then copy its Client ID."),
            p, 2);
    }
    sb_puts(&sb, "</p>\n  <label>");
    sb_append_esc(&sb, tr("Client ID"));
    sb_puts(&sb, "<input name=\"traktClientId\" autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n  <label>");
    sb_append_esc(&sb, tr("Client Secret (optional, for older apps)"));
    sb_puts(&sb, "<input name=\"traktClientSecret\" autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n");

    sb_puts(&sb, "  <h2>YouTube <span>");
    sb_append_esc(&sb, yt_set ? s_set : s_not);
    sb_puts(&sb, "</span></h2>\n  <p>");
    sb_append_esc(&sb, tr("New videos from your subscriptions in YouTube's Top Shelf."));
    sb_puts(&sb, "\n  ");
    {
        const char *p[] = { yt_a };
        sb_append_links(&sb,
            tr("In the %s, make a project, turn on the YouTube Data API v3, and create an OAuth client of the type \xE2\x80\x9CTVs and Limited Input devices\xE2\x80\x9D."),
            p, 1);
    }
    sb_puts(&sb, "\n  ");
    sb_append_esc(&sb, tr("Copy its Client ID and secret."));
    sb_puts(&sb, "\n  ");
    sb_append_esc(&sb, tr("The README's YouTube section has every step."));
    sb_puts(&sb, "</p>\n  <label>");
    sb_append_esc(&sb, tr("Client ID"));
    sb_puts(&sb, "<input name=\"youtubeClientId\" autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n  <label>");
    sb_append_esc(&sb, tr("Client secret"));
    sb_puts(&sb, "<input name=\"youtubeClientSecret\" autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n");

    sb_puts(&sb, "  <h2>Jellyfin <span>");
    sb_append_esc(&sb, jf_set ? s_set : s_not);
    sb_puts(&sb, "</span></h2>\n  <p>");
    sb_append_esc(&sb, tr("Your Jellyfin server's address, if Home+ couldn't find it on its own."));
    sb_puts(&sb, "\n  ");
    {
        const char *p[] = { "<code>http://192.168.1.10:8096</code>" };
        sb_append_links(&sb, tr("Include http:// or https:// and the port, such as %s."), p, 1);
    }
    sb_puts(&sb, "</p>\n  <label>");
    sb_append_esc(&sb, tr("Server URL"));
    sb_puts(&sb, "<input name=\"jellyfinServer\" inputmode=\"url\" placeholder=\"");
    sb_append_esc(&sb, jf_url[0] ? jf_url : "http://192.168.1.10:8096");
    sb_puts(&sb, "\" autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n  <p class=\"small\">");
    sb_append_esc(&sb, tr("Leave a field empty to keep what's there."));
    sb_puts(&sb, "</p>\n  <button>");
    sb_append_esc(&sb, tr("Save"));
    sb_puts(&sb, "</button>\n</form>");

    free(tmdb_a);
    free(yt_a);
    return sb_take(&sb);
}

static char *render_emby_form(const char *server, const char *user)
{
    char *heading = lang_fmt_dup(tr("Sign In to %s"), "Emby");
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "\n<form method=\"post\">\n  <h2>");
    sb_append_esc(&sb, heading ? heading : "Sign In to Emby");
    sb_puts(&sb, "</h2>\n  <p>");
    {
        const char *p[] = { "<code>http://192.168.1.10:8096</code>" };
        sb_append_links(&sb, tr("Include http:// or https:// and the port, such as %s."), p, 1);
    }
    sb_puts(&sb, "</p>\n  <label>");
    sb_append_esc(&sb, tr("Server URL"));
    sb_puts(&sb, "<input name=\"embyServer\" inputmode=\"url\" value=\"");
    sb_append_esc(&sb, server ? server : "");
    sb_puts(&sb, "\" required autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n  <label>");
    sb_append_esc(&sb, tr("User name"));
    sb_puts(&sb, "<input name=\"embyUser\" value=\"");
    sb_append_esc(&sb, user ? user : "");
    sb_puts(&sb, "\" required autocomplete=\"username\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n  <label>");
    sb_append_esc(&sb, tr("Password"));
    sb_puts(&sb, "<input name=\"embyPassword\" type=\"password\" autocomplete=\"current-password\"></label>\n  <p class=\"small\">");
    sb_append_esc(&sb, tr("Your password goes to this server, unencrypted on your own network. Home+ doesn\xE2\x80\x99t keep it."));
    sb_puts(&sb, "</p>\n  <button>");
    sb_append_esc(&sb, tr("Sign In"));
    sb_puts(&sb, "</button>\n</form>");
    free(heading);
    return sb_take(&sb);
}

static char *render_closing(void)
{
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "<p>");
    sb_append_esc(&sb, tr("You can close this page."));
    sb_puts(&sb, "</p>");
    return sb_take(&sb);
}

static char *render_page(const char *title, const KeysNote *notes, size_t nnotes, const char *form_html)
{
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb,
        "<!doctype html><html><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>");
    sb_append_esc(&sb, title ? title : "Home+");
    sb_puts(&sb,
        "</title><style>\n"
        "body{font:16px/1.45 -apple-system,system-ui,sans-serif;background:#111114;color:#eee;margin:0;padding:24px 16px;max-width:560px;margin:auto}\n"
        "h1{font-size:24px;margin:0 0 8px}h2{font-size:18px;margin:28px 0 4px}h2 span{font-size:13px;font-weight:400;color:#999;margin-left:6px}\n"
        "a{color:#6cb4ff}p{color:#bbb;margin:6px 0;overflow-wrap:anywhere}code{color:#ddd;word-break:break-all}.small{font-size:13px;color:#888}\n"
        "label{display:block;margin:12px 0;font-size:14px;color:#ccc}\n"
        "input{display:block;width:100%;box-sizing:border-box;margin-top:4px;padding:12px;font:15px ui-monospace,monospace;border-radius:10px;border:1px solid #333;background:#1c1c20;color:#fff}\n"
        "button{margin-top:20px;width:100%;padding:14px;font-size:17px;font-weight:600;border:0;border-radius:12px;background:#f5f5f7;color:#1c1c1e}\n"
        ".ok{color:#5ad17a}.err{color:#ff6a5f}\n"
        "</style></head><body><h1>Home+</h1>");
    for (size_t i = 0; i < nnotes; i++) {
        sb_puts(&sb, notes[i].ok ? "<p class=\"ok\">" : "<p class=\"err\">");
        sb_append_esc(&sb, notes[i].text);
        sb_puts(&sb, "</p>");
    }
    if (form_html) sb_puts(&sb, form_html);
    sb_puts(&sb, "</body></html>");
    return sb_take(&sb);
}

static void send_html(HttpReq *req, int status, const char *html)
{
    if (!req || !http_req_is_open(req)) return;
    http_reply(req, status, "text/html; charset=utf-8", KEYS_EXTRA_HEADERS,
               html ? html : "", html ? strlen(html) : 0);
}

/* ------------------------------------------------------------------ form parsing */

static void form_free(KeysFormData *f)
{
    free(f->tmdb_key);
    free(f->trakt_id);
    free(f->trakt_secret);
    free(f->youtube_id);
    free(f->youtube_secret);
    free(f->jellyfin_server);
    free(f->emby_server);
    free(f->emby_user);
    if (f->emby_password) {
        memset(f->emby_password, 0, strlen(f->emby_password));
        free(f->emby_password);
    }
    memset(f, 0, sizeof *f);
}

static char *dup_trimmed(const char *s, size_t len)
{
    size_t a = 0, b = len;
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    char *out = malloc(b - a + 1);
    if (!out) return NULL;
    memcpy(out, s + a, b - a);
    out[b - a] = '\0';
    return out;
}

static char *dup_raw(const char *s, size_t len)
{
    char *out = malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

static void form_parse(const char *body, size_t body_len, KeysFormData *out)
{
    memset(out, 0, sizeof *out);
    if (!body || body_len == 0) return;
    if (body_len > KEYS_MAX_BODY) body_len = KEYS_MAX_BODY;

    size_t pos = 0;
    while (pos < body_len) {
        size_t amp = pos;
        while (amp < body_len && body[amp] != '&') amp++;
        size_t eq = pos;
        while (eq < amp && body[eq] != '=') eq++;

        StrBuf kb, vb;
        sb_init(&kb);
        sb_init(&vb);
        int ok_k = url_decode_buf(body + pos, eq - pos, 1, &kb) == 0;
        int ok_v = (eq < amp) ? (url_decode_buf(body + eq + 1, amp - eq - 1, 1, &vb) == 0) : 1;
        if (ok_k && ok_v && kb.data) {
            const char *k = kb.data;
            const char *v = vb.data ? vb.data : "";
            size_t vl = vb.len;
            char **slot = NULL;
            int trim = 1;
            if (strcmp(k, "tmdbKey") == 0) slot = &out->tmdb_key;
            else if (strcmp(k, "traktClientId") == 0) slot = &out->trakt_id;
            else if (strcmp(k, "traktClientSecret") == 0) slot = &out->trakt_secret;
            else if (strcmp(k, "youtubeClientId") == 0) slot = &out->youtube_id;
            else if (strcmp(k, "youtubeClientSecret") == 0) slot = &out->youtube_secret;
            else if (strcmp(k, "jellyfinServer") == 0) slot = &out->jellyfin_server;
            else if (strcmp(k, "embyServer") == 0) slot = &out->emby_server;
            else if (strcmp(k, "embyUser") == 0) slot = &out->emby_user;
            else if (strcmp(k, "embyPassword") == 0) { slot = &out->emby_password; trim = 0; }
            if (slot && !*slot) *slot = trim ? dup_trimmed(v, vl) : dup_raw(v, vl);
        }
        sb_free(&kb);
        sb_free(&vb);
        pos = amp + 1;
    }
}

/* ------------------------------------------------------------------ lifecycle helpers */

static void on_ttl_timer(Loop *loop, void *ctx)
{
    (void)loop;
    KeysPage *kp = ctx;
    kp->timer = 0;
    keys_close(kp);
}

static void close_soon(KeysPage *kp)
{
    if (kp->timer) loop_timer_cancel(kp->opts.loop, kp->timer);
    kp->timer = loop_timer_add(kp->opts.loop, KEYS_CLOSE_SOON_MS, 0, on_ttl_timer, kp);
}

static int waiter_still_open(const KeysWaiter *w)
{
    if (!w || !w->kp || !w->kp->server) return 0;
    return strcmp(w->kp->secret, w->mine_secret) == 0 && w->kp->for_emby == w->for_emby;
}

static int waiter_still_open_cb(void *ctx)
{
    return waiter_still_open((const KeysWaiter *)ctx);
}

static void waiter_detach(KeysWaiter *w)
{
    if (!w->kp) return;
    KeysWaiter **pp = &w->kp->waiters;
    while (*pp) {
        if (*pp == w) { *pp = w->next; break; }
        pp = &(*pp)->next;
    }
    w->next = NULL;
}

static void waiter_free(KeysWaiter *w)
{
    if (!w) return;
    waiter_detach(w);
    form_free(&w->form);
    free(w);
}

static void on_waiter_req_close(HttpReq *req, void *ctx)
{
    (void)req;
    KeysWaiter *w = ctx;
    w->req = NULL;
    /* For Emby GET waiting on suggest(), we can free right away; POST waiters stay alive
     * until their async callback fires (which frees w). */
    if (w->suggest_gen != 0) waiter_free(w);
}

/* ------------------------------------------------------------------ notes helper */

typedef struct {
    KeysNote items[8];
    size_t count;
} NoteList;

static void notes_add(NoteList *nl, int ok, char *text)
{
    if (!text) return;
    if (nl->count >= 8) { free(text); return; }
    nl->items[nl->count].ok = ok;
    nl->items[nl->count].text = text;
    nl->count++;
}

static void notes_free(NoteList *nl)
{
    for (size_t i = 0; i < nl->count; i++) free(nl->items[i].text);
    nl->count = 0;
}

/* ------------------------------------------------------------------ keys POST completion */

static void finish_keys_post(KeysWaiter *w, int tmdb_attempted, int tmdb_ok, LangProblem *tmdb_err)
{
    KeysPage *kp = w->kp;
    if (!kp) {
        problem_free(tmdb_err);
        waiter_free(w);
        return;
    }

    NoteList nl;
    memset(&nl, 0, sizeof nl);
    int failed = 0;

    if (tmdb_attempted) {
        if (tmdb_ok) {
            notes_add(&nl, 1, strdup(tr("TMDB key saved.")));
        } else {
            failed = 1;
            char *s = tmdb_err ? lang_shown(tmdb_err) : strdup("error");
            char *msg = lang_fmt_dup("TMDB: %s", s ? s : "error");
            free(s);
            notes_add(&nl, 0, msg);
        }
    }
    problem_free(tmdb_err);

    const char *trakt_id = w->form.trakt_id ? w->form.trakt_id : "";
    const char *trakt_sec = w->form.trakt_secret ? w->form.trakt_secret : "";
    if (trakt_id[0] || trakt_sec[0]) {
        if (!trakt_id[0]) {
            failed = 1;
            notes_add(&nl, 0, strdup(tr("Trakt needs a Client ID.")));
        } else if (kp->opts.trakt_setup) {
            LangProblem *err = NULL;
            if (kp->opts.trakt_setup(trakt_id, trakt_sec, &err, kp->opts.ctx) == 0) {
                notes_add(&nl, 1, strdup(tr("Trakt saved. On the TV, sign in from Settings \xE2\x86\x92 Accounts \xE2\x86\x92 Trakt.")));
            } else {
                failed = 1;
                char *s = err ? lang_shown(err) : strdup("error");
                notes_add(&nl, 0, lang_fmt_dup("Trakt: %s", s ? s : "error"));
                free(s);
            }
            problem_free(err);
        }
    }

    const char *yt_id = w->form.youtube_id ? w->form.youtube_id : "";
    const char *yt_sec = w->form.youtube_secret ? w->form.youtube_secret : "";
    if (yt_id[0] || yt_sec[0]) {
        if (kp->opts.youtube_setup) {
            LangProblem *err = NULL;
            if (kp->opts.youtube_setup(yt_id, yt_sec, &err, kp->opts.ctx) == 0) {
                notes_add(&nl, 1, strdup(tr("YouTube saved. On the TV, sign in from Settings \xE2\x86\x92 Accounts \xE2\x86\x92 YouTube.")));
            } else {
                failed = 1;
                char *s = err ? lang_shown(err) : strdup("error");
                notes_add(&nl, 0, lang_fmt_dup("YouTube: %s.", s ? s : "error"));
                free(s);
            }
            problem_free(err);
        }
    }

    const char *jf_srv = w->form.jellyfin_server ? w->form.jellyfin_server : "";
    if (jf_srv[0] && kp->opts.jellyfin_set_server) {
        LangProblem *err = NULL;
        if (kp->opts.jellyfin_set_server(jf_srv, &err, kp->opts.ctx) == 0) {
            notes_add(&nl, 1, strdup(tr("Jellyfin server saved. On the TV, sign in from Settings \xE2\x86\x92 Accounts \xE2\x86\x92 Jellyfin.")));
        } else {
            failed = 1;
            char *s = err ? lang_shown(err) : strdup("error");
            notes_add(&nl, 0, lang_fmt_dup("Jellyfin: %s.", s ? s : "error"));
            free(s);
        }
        problem_free(err);
    }

    if (nl.count == 0) notes_add(&nl, 0, strdup(tr("Nothing to save: fill in a field first.")));

    int saved_n = 0;
    for (size_t i = 0; i < nl.count; i++) if (nl.items[i].ok) saved_n++;
    int still = waiter_still_open(w);
    if (saved_n > 0) {
        log_msg("keys page: saved %d", saved_n);
        /* Notify launcher if still on the same page OR no other page replaced it */
        if ((still || !kp->server) && kp->opts.emit) kp->opts.emit("keys", kp->opts.ctx);
    }

    int done = saved_n > 0 && !failed;
    if (w->req && http_req_is_open(w->req)) {
        char *body_html = done ? render_closing() : render_keys_form(kp);
        char *html = render_page(tr("Home+ Keys"), nl.items, nl.count, body_html);
        send_html(w->req, 200, html);
        free(body_html);
        free(html);
    }
    if (done && still) close_soon(kp);

    notes_free(&nl);
    waiter_free(w);
}

static void on_tmdb_done(int ok, LangProblem *err, void *done_ctx)
{
    KeysWaiter *w = done_ctx;
    finish_keys_post(w, 1, ok, err);
}

/* ------------------------------------------------------------------ Emby sign-in & suggest */

static void on_emby_sign_in_done(int ok, LangProblem *err, void *done_ctx)
{
    KeysWaiter *w = done_ctx;
    KeysPage *kp = w->kp;
    if (!kp) {
        problem_free(err);
        waiter_free(w);
        return;
    }

    char *title = lang_fmt_dup(tr("Sign In to %s"), "Emby");
    if (!ok) {
        if (w->req && http_req_is_open(w->req)) {
            KeysNote note;
            note.ok = 0;
            note.text = err ? lang_shown(err) : strdup("error");
            char *form_html = render_emby_form(w->form.emby_server, w->form.emby_user);
            char *html = render_page(title, &note, 1, form_html);
            send_html(w->req, 200, html);
            free(note.text);
            free(form_html);
            free(html);
        }
        problem_free(err);
        free(title);
        waiter_free(w);
        return;
    }
    problem_free(err);

    if (!waiter_still_open(w)) {
        if (w->req && http_req_is_open(w->req)) send_html(w->req, 404, "Not found");
        free(title);
        waiter_free(w);
        return;
    }

    if (kp->opts.emit) kp->opts.emit("keys", kp->opts.ctx);
    if (w->req && http_req_is_open(w->req)) {
        KeysNote note;
        note.ok = 1;
        note.text = lang_fmt_dup(tr("%s connected"), "Emby");
        char *body_html = render_closing();
        char *html = render_page(title, &note, 1, body_html);
        send_html(w->req, 200, html);
        free(note.text);
        free(body_html);
        free(html);
    }
    free(title);
    close_soon(kp);
    waiter_free(w);
}

static void on_emby_suggest_done(const char *value, void *done_ctx)
{
    SuggestCtx *sc = done_ctx;
    KeysPage *kp = sc->kp;
    uint64_t gen = sc->gen;
    if (kp) {
        SuggestCtx **pp = &kp->suggests;
        while (*pp) {
            if (*pp == sc) { *pp = sc->next; break; }
            pp = &(*pp)->next;
        }
    }
    free(sc);
    if (!kp) return;

    const char *suggested = value ? value : "";
    if (kp->for_emby && kp->emby_suggest_gen == gen) {
        kp->emby_suggest_done = 1;
        snprintf(kp->emby_suggested, sizeof kp->emby_suggested, "%s", suggested);
    }

    /* Flush any GET waiters waiting on this suggest generation */
    KeysWaiter *cur = kp->waiters;
    while (cur) {
        KeysWaiter *next = cur->next;
        if (cur->suggest_gen == gen) {
            if (cur->req && http_req_is_open(cur->req)) {
                char *title = lang_fmt_dup(tr("Sign In to %s"), "Emby");
                char *form_html = render_emby_form(suggested, "");
                char *html = render_page(title, NULL, 0, form_html);
                send_html(cur->req, 200, html);
                free(title);
                free(form_html);
                free(html);
            }
            waiter_free(cur);
        }
        cur = next;
    }
}

/* ------------------------------------------------------------------ HTTP handler */

static KeysWaiter *waiter_new(KeysPage *kp, HttpReq *req, uint64_t suggest_gen)
{
    KeysWaiter *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->kp = kp;
    w->req = req;
    snprintf(w->mine_secret, sizeof w->mine_secret, "%s", kp->secret);
    w->for_emby = kp->for_emby;
    w->suggest_gen = suggest_gen;
    w->next = kp->waiters;
    kp->waiters = w;
    http_req_hold(req, on_waiter_req_close, w);
    return w;
}

static void on_http_req(HttpReq *req, void *ctx)
{
    KeysPage *kp = ctx;
    const char *raw_path = http_req_raw_pathname(req);
    char want_path[40];
    snprintf(want_path, sizeof want_path, "/%s", kp->secret);

    if (!kp->secret[0] || !const_time_eq(raw_path, strlen(raw_path), want_path, strlen(want_path))) {
        send_html(req, 404, "Not found");
        return;
    }

    const char *method = http_req_method(req);
    int is_post = strcmp(method, "POST") == 0;

    if (kp->for_emby) {
        if (!is_post) {
            if (!kp->emby_suggest_done) {
                if (!waiter_new(kp, req, kp->emby_suggest_gen)) send_html(req, 500, "Error");
                return;
            }
            char *title = lang_fmt_dup(tr("Sign In to %s"), "Emby");
            char *form_html = render_emby_form(kp->emby_suggested, "");
            char *html = render_page(title, NULL, 0, form_html);
            send_html(req, 200, html);
            free(title);
            free(form_html);
            free(html);
            return;
        }
        KeysWaiter *w = waiter_new(kp, req, 0);
        if (!w) { send_html(req, 500, "Error"); return; }
        size_t blen = 0;
        const char *body = http_req_body(req, &blen);
        form_parse(body, blen, &w->form);
        if (!kp->opts.emby_sign_in) {
            on_emby_sign_in_done(0, problem_raw("Emby unavailable"), w);
            return;
        }
        kp->opts.emby_sign_in(w->form.emby_server ? w->form.emby_server : "",
                              w->form.emby_user ? w->form.emby_user : "",
                              w->form.emby_password ? w->form.emby_password : "",
                              waiter_still_open_cb, w,
                              on_emby_sign_in_done, w, kp->opts.ctx);
        return;
    }

    /* API keys mode */
    if (!is_post) {
        char *form_html = render_keys_form(kp);
        char *html = render_page(tr("Home+ Keys"), NULL, 0, form_html);
        send_html(req, 200, html);
        free(form_html);
        free(html);
        return;
    }

    KeysWaiter *w = waiter_new(kp, req, 0);
    if (!w) { send_html(req, 500, "Error"); return; }
    size_t blen = 0;
    const char *body = http_req_body(req, &blen);
    form_parse(body, blen, &w->form);

    if (w->form.tmdb_key && w->form.tmdb_key[0] && kp->opts.tmdb_set_key) {
        kp->opts.tmdb_set_key(w->form.tmdb_key, on_tmdb_done, w, kp->opts.ctx);
        return;
    }
    finish_keys_post(w, 0, 0, NULL);
}

/* ------------------------------------------------------------------ public API */

KeysPage *keys_new(const KeysOpts *opts)
{
    if (!opts || !opts->loop) return NULL;
    KeysPage *kp = calloc(1, sizeof *kp);
    if (!kp) return NULL;
    kp->opts = *opts;
    return kp;
}

void keys_close(KeysPage *kp)
{
    if (!kp) return;
    if (kp->timer) {
        loop_timer_cancel(kp->opts.loop, kp->timer);
        kp->timer = 0;
    }
    if (kp->server) {
        HttpServer *s = kp->server;
        kp->server = NULL; /* clear before stop so close callbacks see !kp->server */
        http_server_stop(s);
        log_msg("keys page closed");
    }
    kp->for_emby = 0;
    kp->emby_suggest_done = 0;
    kp->emby_suggest_gen++;
    kp->emby_suggested[0] = '\0';
    kp->secret[0] = '\0';
    kp->url[0] = '\0';
}

void keys_free(KeysPage *kp)
{
    if (!kp) return;
    keys_close(kp);
    /* Detach any remaining in-flight async POST waiters & suggest calls so late callbacks free safely */
    KeysWaiter *cur = kp->waiters;
    kp->waiters = NULL;
    while (cur) {
        KeysWaiter *next = cur->next;
        cur->kp = NULL;
        cur->next = NULL;
        cur->req = NULL;
        cur = next;
    }
    SuggestCtx *sc = kp->suggests;
    kp->suggests = NULL;
    while (sc) {
        SuggestCtx *next = sc->next;
        sc->kp = NULL;
        sc->next = NULL;
        sc = next;
    }
    free(kp);
}

int keys_open(KeysPage *kp, const char *wanted, LangProblem **out_err)
{
    if (out_err) *out_err = NULL;
    if (!kp) return -1;

    char host[256] = "";
    const char *env_host = env_str("HOMEPLUS_KEYS_HOST", NULL);
    if (env_host) {
        snprintf(host, sizeof host, "%s", env_host);
    } else if (lan_address(host, sizeof host) != 0 || !host[0]) {
        if (out_err) *out_err = problem_raw(tn("The TV isn\xE2\x80\x99t on a network"));
        return -1;
    }

    int want_emby = wanted && strcmp(wanted, "emby") == 0;
    kp->for_emby = want_emby;
    kp->emby_suggest_gen++;
    kp->emby_suggested[0] = '\0';
    if (want_emby && kp->opts.emby_suggest) {
        kp->emby_suggest_done = 0;
        SuggestCtx *sc = calloc(1, sizeof *sc);
        if (sc) {
            sc->kp = kp;
            sc->gen = kp->emby_suggest_gen;
            sc->next = kp->suggests;
            kp->suggests = sc;
            kp->opts.emby_suggest(on_emby_suggest_done, sc, kp->opts.ctx);
        } else {
            kp->emby_suggest_done = 1;
        }
    } else {
        kp->emby_suggest_done = 1;
    }

    int64_t ttl = env_i64("HOMEPLUS_KEYS_TTL_MS", KEYS_DEFAULT_TTL_MS);
    if (ttl <= 0) ttl = KEYS_DEFAULT_TTL_MS;
    if (kp->timer) loop_timer_cancel(kp->opts.loop, kp->timer);
    kp->timer = loop_timer_add(kp->opts.loop, ttl, 0, on_ttl_timer, kp);

    if (kp->server) return 0;

    if (random_hex(kp->secret, 16) != 0) {
        keys_close(kp);
        if (out_err) *out_err = problem_raw("random token failed");
        return -1;
    }

    HttpServerOpts sopts = {
        .max_body_bytes = KEYS_MAX_BODY,
        .max_header_bytes = 16384,
        .headers_timeout_ms = 10000,
        .request_timeout_ms = 30000
    };
    int port = env_int("HOMEPLUS_KEYS_PORT", 0);
    kp->server = http_server_start_opts(kp->opts.loop, "0.0.0.0", port, &sopts, on_http_req, kp);
    if (!kp->server) {
        keys_close(kp);
        if (out_err) *out_err = problem_raw("could not open keys page server");
        return -1;
    }
    int bound = http_server_port(kp->server);
    snprintf(kp->url, sizeof kp->url, "http://%s:%d/%s", host, bound, kp->secret);
    log_msg("keys page open on port %d", bound);
    return 0;
}

cJSON *keys_status_json(const KeysPage *kp)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    int tmdb_ok = kp && kp->opts.tmdb_configured ? !!kp->opts.tmdb_configured(kp->opts.ctx) : 0;
    int trakt_ok = kp && kp->opts.trakt_configured ? !!kp->opts.trakt_configured(kp->opts.ctx) : 0;
    int yt_ok = kp && kp->opts.youtube_configured ? !!kp->opts.youtube_configured(kp->opts.ctx) : 0;
    int jf_ok = kp ? keys_jellyfin_url(kp)[0] != '\0' : 0;
    int emby_ok = kp && kp->opts.emby_connected ? !!kp->opts.emby_connected(kp->opts.ctx) : 0;

    cJSON_AddBoolToObject(o, "open", kp && kp->server != NULL);
    cJSON_AddStringToObject(o, "url", kp ? kp->url : "");
    cJSON_AddBoolToObject(o, "tmdb", tmdb_ok);
    cJSON_AddBoolToObject(o, "trakt", trakt_ok);
    cJSON_AddBoolToObject(o, "youtube", yt_ok);
    cJSON_AddBoolToObject(o, "jellyfin", jf_ok);
    cJSON_AddBoolToObject(o, "emby", emby_ok);
    return o;
}

int keys_is_open(const KeysPage *kp)
{
    return kp && kp->server != NULL;
}

const char *keys_url(const KeysPage *kp)
{
    return kp ? kp->url : "";
}

int keys_qr_png(const KeysPage *kp, uint8_t **out_png, size_t *out_len)
{
    if (out_png) *out_png = NULL;
    if (out_len) *out_len = 0;
    if (!kp || !kp->url[0]) return -1;
    return qr_png_str(kp->url, 10, out_png, out_len);
}
