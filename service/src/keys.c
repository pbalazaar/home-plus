/* Home+ native service: the keys page, served on the local network while the TV shows its QR code.
 * It takes the keys, or Emby's sign-in, or the wallpaper: a picture, or an Immich album's share link, or a person's name and picture. */
#include "keys.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "faces.h"
#include "http_server.h"
#include "qr.h"
#include "util.h"
#include "wallpaper.h"

#define KEYS_DEFAULT_TTL_MS (10LL * 60 * 1000)
#define KEYS_CLOSE_SOON_MS  500
#define KEYS_MAX_BODY       8192            /* a form; the picture may be WALLPAPER_MAX_BYTES */
#define KEYS_PERSON_BODY    (320 * 1024)    /* two names and two small pictures, as text (FACE_BYTES) */
#define KEYS_REQUEST_MS     (5 * 60 * 1000) /* a photo over slow Wi-Fi takes a while */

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
    char *immich_link;
    char *mine;
    char *mine_picture;
    char *name;
    char *picture;
} KeysFormData;

/* What the page is open for. */
typedef enum { PAGE_KEYS, PAGE_EMBY, PAGE_WALLPAPER, PAGE_PERSON } PageMode;

typedef struct KeysWaiter {
    HttpReq *req; /* NULL if client disconnected before completion */
    char mine_secret[33];
    PageMode mode;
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
    char url[320]; /* http://<host>:<port>/<secret> */
    PageMode mode;
    char person[16]; /* whose name it asks for, "": someone new */
    int stay;        /* ...who isn't in use at once */
    int emby_suggest_done;
    uint64_t emby_suggest_gen;
    char *emby_suggested; /* NULL until one is found */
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
        if (!(ifa->ifa_flags & IFF_UP) || !(ifa->ifa_flags & IFF_RUNNING)) continue; /* (as Node lists them) */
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

/* Escapes `text` first, then splices trusted HTML snippets into %s / %N$s (and %% -> %),
 * so a translation can never inject markup. */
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

static void append_name(StrBuf *sb, const char *label, const char *field, const char *value)
{
    sb_puts(sb, "  <label>");
    sb_append_esc(sb, label);
    sb_printf(sb, "<input name=\"%s\" value=\"", field);
    sb_append_esc(sb, value ? value : "");
    sb_puts(sb, "\" required maxlength=\"24\" autocomplete=\"off\" autocapitalize=\"words\"></label>\n");
}

/* A picture for them, if they like: the script puts it in the form's own field, so one press of Save sends it all */
static void append_face(StrBuf *sb, const char *field)
{
    sb_puts(sb, "  <label>");
    sb_append_esc(sb, tr("Picture (optional)"));
    sb_printf(sb, "<input type=\"file\" accept=\"image/*\" data-for=\"%s\"></label>\n"
                  "  <div id=\"%s-avatars\" hidden><p>", field, field);
    sb_append_esc(sb, tr("Or choose an avatar"));
    sb_printf(sb, "</p></div>\n"
                  "  <canvas id=\"%s-shown\" class=\"face\" width=\"%d\" height=\"%d\" hidden></canvas>\n"
                  "  <p class=\"err\" id=\"%s-note\"></p>\n  <input type=\"hidden\" name=\"%s\" id=\"%s\">\n",
              field, FACE_SIDE, FACE_SIDE, field, field, field);
}

/* A photo is cut to a square on the phone, as the TV shows it, and made as small as the TV needs it: of a tall one, more is
 * left out below than above, where a face is. The avatars are the phone's own emoji on a colour, drawn there too: to the TV each
 * is a picture like any other, and none is in Home+'s package. */
static const char FACE_SCRIPT[] =
    ";\n"
    "  var AVATARS = [['\\uD83E\\uDD8A', '#5b8def'], ['\\uD83D\\uDC3C', '#3fa66b'], ['\\uD83E\\uDD81', '#2f9aa8'], ['\\uD83D\\uDC31', '#a463d9'],\n"
    "    ['\\uD83D\\uDC36', '#e0893a'], ['\\uD83D\\uDC38', '#e0679a'], ['\\uD83D\\uDC35', '#d9b23c'], ['\\uD83E\\uDD84', '#6d6bd6'],\n"
    "    ['\\uD83D\\uDC19', '#3b7fc4'], ['\\uD83E\\uDD89', '#5a7d52'], ['\\uD83E\\uDD16', '#d2604f'], ['\\uD83D\\uDC7D', '#54506e']];\n"
    "  function avatar(ctx, side, one) {\n"
    "    var shade = ctx.createLinearGradient(0, 0, 0, side), size, y = side / 2;\n"
    "    ctx.fillStyle = one[1];\n"
    "    ctx.fillRect(0, 0, side, side);\n"
    "    shade.addColorStop(0, 'rgba(255,255,255,.28)');\n"
    "    shade.addColorStop(1, 'rgba(0,0,0,.16)');\n"
    "    ctx.fillStyle = shade;\n"
    "    ctx.fillRect(0, 0, side, side);\n"
    "    ctx.fillStyle = '#000';\n"
    "    ctx.font = Math.round(side * 0.58) + 'px sans-serif';\n"
    "    ctx.textAlign = 'center';\n"
    "    ctx.textBaseline = 'middle';\n"
    "    size = ctx.measureText(one[0]);\n"
    "    if (size.actualBoundingBoxAscent) y += (size.actualBoundingBoxAscent - size.actualBoundingBoxDescent) / 2; /* (the middle of what's drawn) */\n"
    "    ctx.fillText(one[0], side / 2, y);\n"
    "  }\n"
    "  function chosen(file) {\n"
    "    var id = file.getAttribute('data-for'), canvas = document.getElementById(id + '-shown');\n"
    "    var field = document.getElementById(id), note = document.getElementById(id + '-note');\n"
    "    var row = document.getElementById(id + '-avatars');\n"
    "    function done() {\n"
    "      field.value = canvas.toDataURL('image/jpeg', 0.88).split(',')[1] || '';\n"
    "      canvas.hidden = false;\n"
    "    }\n"
    "    function offer(one) {\n"
    "      var button = document.createElement('button'), small = document.createElement('canvas');\n"
    "      button.type = 'button';\n"
    "      button.className = 'avatar';\n"
    "      button.setAttribute('aria-label', one[0]);\n"
    "      small.width = small.height = 112;\n"
    "      avatar(small.getContext('2d'), 112, one);\n"
    "      button.appendChild(small);\n"
    "      button.onclick = function () {\n"
    "        turn++;\n"
    "        file.value = '';\n"
    "        note.textContent = '';\n"
    "        avatar(canvas.getContext('2d'), canvas.width, one);\n"
    "        done();\n"
    "      };\n"
    "      row.appendChild(button);\n"
    "    }\n"
    "    var turn = 0; /* (a photo still being opened when an avatar is picked, or another photo, isn't wanted any more) */\n"
    "    if (canvas.getContext) {\n"
    "      for (var i = 0; i < AVATARS.length; i++) offer(AVATARS[i]);\n"
    "      row.hidden = false;\n"
    "    }\n"
    "    file.onchange = function () {\n"
    "      var photo = file.files && file.files[0], mine = ++turn;\n"
    "      field.value = '';\n"
    "      note.textContent = '';\n"
    "      canvas.hidden = true;\n"
    "      if (!photo) return;\n"
    "      if (!canvas.getContext || !window.URL || !URL.createObjectURL) { note.textContent = say.old; return; }\n"
    "      var img = new Image(), at = URL.createObjectURL(photo);\n"
    "      img.onerror = function () { URL.revokeObjectURL(at); if (mine === turn) note.textContent = say.unread; };\n"
    "      img.onload = function () {\n"
    "        var w = img.naturalWidth, h = img.naturalHeight, side = Math.min(w, h), ctx = canvas.getContext('2d');\n"
    "        URL.revokeObjectURL(at);\n"
    "        if (mine !== turn) return;\n"
    "        if (!side) { note.textContent = say.unread; return; }\n"
    "        ctx.fillStyle = '#fff'; /* (behind a picture that's clear in places) */\n"
    "        ctx.fillRect(0, 0, canvas.width, canvas.height);\n"
    "        ctx.imageSmoothingQuality = 'high';\n"
    "        ctx.drawImage(img, Math.floor((w - side) / 2), Math.floor((h - side) / 3), side, side, 0, 0, canvas.width, canvas.height);\n"
    "        done();\n"
    "      };\n"
    "      img.src = at;\n"
    "    };\n"
    "  }\n"
    "  var files = document.querySelectorAll('input[type=file]');\n"
    "  for (var i = 0; i < files.length; i++) { files[i].value = ''; chosen(files[i]); } /* (Back shows the page as it was left) */\n"
    "})();</script>";

static void sb_append_js(StrBuf *sb, const char *json);

/* A name: someone's new one, or someone new's, and whoever is here already is asked for theirs with the first one added */
static char *render_person_form(const KeysPage *kp, const char *mine, const char *name)
{
    char now[128] = "";
    int wants_mine = 0;
    kp->opts.person_asked(kp->person, now, sizeof now, &wants_mine, kp->opts.ctx);
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "\n<form method=\"post\">\n  <h2>");
    sb_append_esc(&sb, kp->person[0] ? tr("Name and Picture") : tr("Add Profile"));
    sb_puts(&sb, "</h2>\n");
    if (!kp->person[0]) {
        sb_puts(&sb, "  <p>");
        sb_append_esc(&sb, tr("Everyone has their own accounts, apps, look and settings. The Home button and the TV’s own settings are shared."));
        sb_puts(&sb, "</p>\n");
    }
    if (wants_mine) {
        append_name(&sb, tr("Name of whoever uses this TV now"), "mine", mine);
        append_face(&sb, "minePicture");
    }
    append_name(&sb, kp->person[0] ? tr("Name") : tr("Name of the new person"), "name", name ? name : now);
    append_face(&sb, "picture");
    sb_puts(&sb, "  <button>");
    sb_append_esc(&sb, tr("Save"));
    sb_puts(&sb, "</button>\n</form>\n<script>(function () {\n  var say = ");
    cJSON *say = cJSON_CreateObject();
    cJSON_AddStringToObject(say, "unread", tr("This page can\xE2\x80\x99t open that picture. Try another one."));
    cJSON_AddStringToObject(say, "old", tr("This browser can\xE2\x80\x99t prepare the picture. Try another browser."));
    char *json = cJSON_PrintUnformatted(say);
    sb_append_js(&sb, json ? json : "{}");
    sb_puts(&sb, FACE_SCRIPT);
    free(json);
    cJSON_Delete(say);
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

/* A value in the page's script: JSON, without what would end the script early. */
static void sb_append_js(StrBuf *sb, const char *json)
{
    for (const char *p = json; *p; p++) {
        if (*p == '<') {
            sb_puts(sb, "\\u003c");
        } else if (p[0] == '\xE2' && p[1] == '\x80' && (p[2] == '\xA8' || p[2] == '\xA9')) { /* U+2028, U+2029 */
            sb_puts(sb, p[2] == '\xA8' ? "\\u2028" : "\\u2029");
            p += 2;
        } else {
            sb_putc(sb, *p);
        }
    }
}

/* The rest of the wallpaper page's script, after cut(). */
static const char WALLPAPER_SCRIPT[] =
    ";\n"
    "  var form = document.getElementById('form'), file = document.getElementById('file'), canvas = document.getElementById('cut');\n"
    "  var fit = document.getElementById('fit'), note = document.getElementById('note'), send = document.getElementById('send');\n"
    /* (Safari's Back shows the page as it was left: the button works again then) */
    "  var album = document.getElementById('album'), use = document.getElementById('use'), label = use && use.textContent;\n"
    "  if (album) {\n"
    "    album.onsubmit = function () { use.disabled = true; use.textContent = say.checking; };\n"
    "    window.onpageshow = function () { use.disabled = false; use.textContent = label; };\n"
    "  }\n"
    "  function tell(text, ok) { note.className = ok ? 'ok' : 'err'; note.textContent = text; }\n"
    "  function ready(on) { send.disabled = !on; canvas.hidden = !on; fit.hidden = !on; }\n"
    "  file.onchange = function () {\n"
    "    var chosen = file.files && file.files[0];\n"
    "    ready(false);\n"
    "    tell('');\n"
    "    if (!chosen) return;\n"
    "    if (!canvas.toBlob || !window.URL || !URL.createObjectURL) return tell(say.old);\n"
    "    var img = new Image(), at = URL.createObjectURL(chosen);\n"
    "    img.onerror = function () { URL.revokeObjectURL(at); tell(say.unread); };\n"
    "    img.onload = function () {\n"
    "      var c = cut(img.naturalWidth, img.naturalHeight);\n"
    "      if (c) {\n"
    "        canvas.width = c.w;\n"
    "        canvas.height = c.h;\n"
    "        var ctx = canvas.getContext('2d');\n"
    "        ctx.imageSmoothingQuality = 'high'; /* (a photo is shrunk to half or less, and a browser's own choice may be its coarsest) */\n"
    "        ctx.drawImage(img, c.sx, c.sy, c.sw, c.sh, 0, 0, c.w, c.h);\n"
    "      }\n"
    "      URL.revokeObjectURL(at);\n"
    "      if (!c) return tell(say.small);\n"
    "      ready(true);\n"
    "    };\n"
    "    img.src = at;\n"
    "  };\n"
    "  function failed(text) { tell(text || say.failed); send.disabled = false; }\n"
    "  function post(blob) {\n"
    "    var x = new XMLHttpRequest();\n"
    "    x.open('POST', location.href);\n"
    "    x.setRequestHeader('Content-Type', 'image/jpeg');\n"
    "    x.onload = function () {\n"
    "      var a = {};\n"
    "      try { a = JSON.parse(x.responseText) || {}; } catch (e) { /* (not the page's answer) */ }\n"
    "      if (x.status !== 200 || !a.ok) return failed(a.error);\n"
    "      while (form.firstChild) form.removeChild(form.firstChild);\n"
    "      if (album) album.parentNode.removeChild(album);\n"
    "      var done = document.createElement('p'), close = document.createElement('p');\n"
    "      done.className = 'ok';\n"
    "      done.textContent = say.saved;\n"
    "      close.textContent = say.close;\n"
    "      form.appendChild(done);\n"
    "      form.appendChild(close);\n"
    "    };\n"
    "    x.onerror = function () { failed(); };\n"
    "    x.send(blob);\n"
    "  }\n"
    "  send.onclick = function () {\n"
    "    send.disabled = true;\n"
    "    tell(say.sending, true);\n"
    "    canvas.toBlob(function (first) {\n"
    "      if (!first) return failed();\n"
    "      if (first.size <= 3000000) return post(first);\n"
    "      canvas.toBlob(function (smaller) { if (smaller) post(smaller); else failed(); }, 'image/jpeg', 0.7);\n"
    "    }, 'image/jpeg', 0.9);\n"
    "  };\n"
    "})();</script>";

/* The other way to a wallpaper: an album's share link, and why the last one sent wasn't taken (NULL: none was). The
 * answer to it opens at this form (#album), which is below the picture's. */
static void append_album_form(StrBuf *sb, const char *link, const char *why)
{
    sb_puts(sb, "\n<form id=\"album\" method=\"post\" action=\"#album\">\n  <h2>");
    sb_append_esc(sb, tr("Or an Immich Album"));
    sb_puts(sb, "</h2>\n");
    if (why) {
        sb_puts(sb, "  <p class=\"err\">");
        sb_append_esc(sb, why);
        sb_puts(sb, "</p>\n");
    }
    sb_puts(sb, "  <p>");
    sb_append_esc(sb, tr("Your TV shows its landscape photos, one after another."));
    sb_puts(sb, "\n  ");
    sb_append_esc(sb, tr("In Immich, open the album, choose Share, then Create link, and leave its password empty."));
    sb_puts(sb, "</p>\n  <label>");
    sb_append_esc(sb, tr("Share link"));
    sb_puts(sb, "<input name=\"immichLink\" inputmode=\"url\" placeholder=\"https://immich.example.com/share/\xE2\x80\xA6\" value=\"");
    sb_append_esc(sb, link);
    sb_puts(sb, "\" required autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"></label>\n  <p class=\"small\">");
    sb_append_esc(sb, tr("The link stays on your TV."));
    sb_puts(sb, "</p>\n  <button id=\"use\">");
    sb_append_esc(sb, tr("Use This Album"));
    sb_puts(sb, "</button>\n</form>");
}

/* The wallpaper: a picture from the phone. Its script draws the one chosen on a canvas, cut as the TV will show it
 * (wallpaper_cut_js: the same cut()), so what's seen on the phone is what's sent: a JPEG no larger than the TV's
 * screen, as the request's body. A photo as the phone keeps it is too big for the TV to open. Or an album, which needs
 * no script. */
static char *render_wallpaper_form(const KeysPage *kp, const char *link, const char *why)
{
    cJSON *say = cJSON_CreateObject();
    cJSON_AddStringToObject(say, "unread", tr("This page can\xE2\x80\x99t open that picture. Try another one."));
    cJSON_AddStringToObject(say, "small", tr("That picture is too small for a TV\xE2\x80\x99s screen."));
    cJSON_AddStringToObject(say, "old", tr("This browser can\xE2\x80\x99t prepare the picture. Try another browser."));
    cJSON_AddStringToObject(say, "sending", tr("Sending\xE2\x80\xA6"));
    cJSON_AddStringToObject(say, "failed",
                            tr("The picture didn\xE2\x80\x99t reach the TV. Is the QR code still on its screen?"));
    cJSON_AddStringToObject(say, "saved", tr("Wallpaper saved. It\xE2\x80\x99s on your TV now."));
    cJSON_AddStringToObject(say, "close", tr("You can close this page."));
    cJSON_AddStringToObject(say, "checking", tr("Checking\xE2\x80\xA6"));
    char *json = cJSON_PrintUnformatted(say);
    cJSON_Delete(say);

    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "\n<form id=\"form\">\n  <h2>");
    sb_append_esc(&sb, tr("Wallpaper"));
    sb_puts(&sb, "</h2>\n  <p>");
    sb_append_esc(&sb, tr("A picture of your own, shown on your TV behind your apps."));
    sb_puts(&sb, "</p>\n  <label>");
    sb_append_esc(&sb, tr("Your picture"));
    sb_puts(&sb, "<input id=\"file\" type=\"file\" accept=\"image/*\"></label>\n"
                 "  <canvas id=\"cut\" hidden></canvas>\n"
                 "  <p class=\"small\" id=\"fit\" hidden>");
    sb_append_esc(&sb, tr("Cut to fit the TV\xE2\x80\x99s screen, as shown. It stays on your TV."));
    sb_puts(&sb, "</p>\n  <p id=\"note\"></p>\n  <button id=\"send\" type=\"button\" disabled>");
    sb_append_esc(&sb, tr("Send to TV"));
    sb_puts(&sb, "</button>\n  <noscript><p class=\"err\">");
    sb_append_esc(&sb, tr("This page needs JavaScript, to shrink the picture before it\xE2\x80\x99s sent."));
    sb_puts(&sb, "</p></noscript>\n</form>");
    if (kp->opts.wallpaper_album) append_album_form(&sb, link, why);
    sb_puts(&sb, "\n<script>(function () {\n  var say = ");
    sb_append_js(&sb, json ? json : "{}");
    sb_puts(&sb, ", cut = ");
    sb_puts(&sb, wallpaper_cut_js());
    sb_puts(&sb, WALLPAPER_SCRIPT);
    free(json);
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
        "input[type=file]{font:15px -apple-system,system-ui,sans-serif}canvas{display:block;width:100%;margin:16px 0 8px;border-radius:12px}\n"
        "button{margin-top:20px;width:100%;padding:14px;font-size:17px;font-weight:600;border:0;border-radius:12px;background:#f5f5f7;color:#1c1c1e}\n"
        "button:disabled{opacity:.4}[hidden]{display:none}\n"
        ".face{width:128px;height:128px;border-radius:50%}\n"
        "button.avatar{display:inline-block;width:56px;height:56px;margin:4px 8px 4px 0;padding:0;border-radius:50%;background:none;overflow:hidden;vertical-align:top}.avatar canvas{width:56px;height:56px;margin:0;border-radius:50%}\n"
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
    free(f->immich_link);
    free(f->mine);
    free(f->mine_picture);
    free(f->name);
    free(f->picture);
    memset(f, 0, sizeof *f);
}

/* The bytes of a space JavaScript's trim() takes off, at s: ASCII's and Unicode's (0: not one). A phone's paste can
 * bring a no-break space along. */
static size_t space_len(const char *s, size_t len)
{
    const unsigned char *u = (const unsigned char *)s;
    if (len >= 1 && (u[0] == ' ' || (u[0] >= '\t' && u[0] <= '\r'))) return 1;
    if (len >= 2 && u[0] == 0xC2 && u[1] == 0xA0) return 2; /* U+00A0 */
    if (len < 3) return 0;
    if (u[0] == 0xE1 && u[1] == 0x9A && u[2] == 0x80) return 3; /* U+1680 */
    if (u[0] == 0xE2 && u[1] == 0x80 && ((u[2] >= 0x80 && u[2] <= 0x8A) || u[2] == 0xA8 || u[2] == 0xA9 || u[2] == 0xAF))
        return 3; /* U+2000-200A, U+2028, U+2029, U+202F */
    if (u[0] == 0xE2 && u[1] == 0x81 && u[2] == 0x9F) return 3; /* U+205F */
    if (u[0] == 0xE3 && u[1] == 0x80 && u[2] == 0x80) return 3; /* U+3000 */
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) return 3; /* U+FEFF */
    return 0;
}

static char *dup_trimmed(const char *s, size_t len)
{
    size_t a = 0, b = len, n;
    while (a < b && (n = space_len(s + a, b - a)) > 0) a += n;
    for (;;) {
        for (n = 3; n > 0; n--)
            if (b - a >= n && space_len(s + b - n, n) == n) break;
        if (!n) break;
        b -= n;
    }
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

/* As URLSearchParams decodes: "+" is a space, and a "%" that starts no two hex digits stays as it is. */
static void form_decode(StrBuf *out, const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = s[i] == '+' ? ' ' : s[i];
        int hi, lo;
        if (c == '%' && i + 2 < len && (hi = hex_digit(s[i + 1])) >= 0 && (lo = hex_digit(s[i + 2])) >= 0) {
            c = (char)(hi << 4 | lo);
            i += 2;
        }
        if (c) sb_putc(out, c);
        else sb_puts(out, "\xEF\xBF\xBD"); /* a NUL would cut the text short */
    }
}

static void form_parse(const char *body, size_t body_len, KeysFormData *out)
{
    memset(out, 0, sizeof *out);
    /* One too large counts as empty (the server keeps none of one that is) */
    if (!body || body_len == 0 || body_len > KEYS_PERSON_BODY) return;
    if (body[0] == '?') { /* (as URLSearchParams takes it) */
        body++;
        body_len--;
    }

    size_t pos = 0;
    while (pos < body_len) {
        size_t amp = pos;
        while (amp < body_len && body[amp] != '&') amp++;
        size_t eq = pos;
        while (eq < amp && body[eq] != '=') eq++;

        StrBuf kb, vb;
        sb_init(&kb);
        sb_init(&vb);
        form_decode(&kb, body + pos, eq - pos);
        if (eq < amp) form_decode(&vb, body + eq + 1, amp - eq - 1);
        if (kb.data) {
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
            else if (strcmp(k, "immichLink") == 0) slot = &out->immich_link;
            else if (strcmp(k, "mine") == 0) slot = &out->mine;
            else if (strcmp(k, "minePicture") == 0) slot = &out->mine_picture;
            else if (strcmp(k, "name") == 0) slot = &out->name;
            else if (strcmp(k, "picture") == 0) slot = &out->picture;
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
    return strcmp(w->kp->secret, w->mine_secret) == 0 && w->kp->mode == w->mode;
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
    if (kp->mode == PAGE_EMBY && kp->emby_suggest_gen == gen) {
        kp->emby_suggest_done = 1;
        free(kp->emby_suggested);
        kp->emby_suggested = strdup(suggested);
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
    w->mode = (PageMode)http_req_mark(req);
    w->suggest_gen = suggest_gen;
    w->next = kp->waiters;
    kp->waiters = w;
    http_req_hold(req, on_waiter_req_close, w);
    return w;
}

/* /^image\/jpeg\s*(;|$)/i */
static int is_jpeg_type(const char *type)
{
    if (!type || strncasecmp(type, "image/jpeg", 10) != 0) return 0;
    const char *p = type + 10;
    while (*p == ' ' || *p == '\t') p++;
    return !*p || *p == ';';
}

static void send_answer(HttpReq *req, int status, const char *error)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", !error);
    if (error) cJSON_AddStringToObject(o, "error", error);
    char *s = cJSON_PrintUnformatted(o);
    if (s && http_req_is_open(req))
        http_reply(req, status, "application/json", KEYS_EXTRA_HEADERS, s, strlen(s));
    free(s);
    cJSON_Delete(o);
}

static void send_wallpaper_page(HttpReq *req, const KeysNote *note, char *form_html) /* takes form_html */
{
    char *html = render_page(tr("Home+ Wallpaper"), note, note ? 1 : 0, form_html);
    send_html(req, 200, html);
    free(form_html);
    free(html);
}

/* The album's first picture is on the TV (the launcher has heard of it from wallpaper.c), or the reason why not */
static void on_album_done(int ok, LangProblem *err, void *done_ctx)
{
    KeysWaiter *w = done_ctx;
    if (w->kp && w->req && http_req_is_open(w->req)) {
        char *why = ok ? NULL : err ? lang_shown(err) : strdup("error");
        KeysNote saved = { 1, (char *)tr("Wallpaper saved. It\xE2\x80\x99s on your TV now.") };
        send_wallpaper_page(w->req, ok ? &saved : NULL, ok ? render_closing() : render_wallpaper_form(w->kp, w->form.immich_link, why));
        free(why);
    }
    if (ok && waiter_still_open(w)) close_soon(w->kp);
    problem_free(err);
    waiter_free(w);
}

/* 1 if what was sent is the album's form, which is then on its way */
static int take_album(KeysPage *kp, HttpReq *req)
{
    size_t len = 0;
    const char *body = http_req_body(req, &len);
    KeysFormData form;
    form_parse(body, len, &form);
    KeysWaiter *w = form.immich_link && kp->opts.wallpaper_album ? waiter_new(kp, req, 0) : NULL;
    if (!w) {
        form_free(&form);
        return 0;
    }
    w->form = form;
    kp->opts.wallpaper_album(w->form.immich_link, waiter_still_open_cb, w, on_album_done, w, kp->opts.ctx);
    return 1;
}

/* The wallpaper's page, and the picture its script sends back: kept if it's what that script makes (wallpaper.c
 * looks), and the launcher hears of it from there. The script reads the answer, so it's JSON. The album's form is one
 * the browser sends by itself: a page is the answer to that. */
static void handle_picture(KeysPage *kp, HttpReq *req, int is_post)
{
    if (kp->mode != PAGE_WALLPAPER) {
        send_html(req, 404, "Not found");
        return;
    }
    if (!is_post) {
        send_wallpaper_page(req, NULL, render_wallpaper_form(kp, "", NULL));
        return;
    }
    if (!is_jpeg_type(http_req_header(req, "Content-Type"))) {
        if (take_album(kp, req)) return;
        send_answer(req, 415, tr("That isn\xE2\x80\x99t a JPEG picture"));
        return;
    }
    size_t len = 0;
    const char *body = http_req_body(req, &len);
    if (http_req_body_large(req) || len > WALLPAPER_MAX_BYTES) {
        send_answer(req, 413, tr("The picture is too large"));
        return;
    }
    LangProblem *err = kp->opts.wallpaper_save(body, len, kp->opts.ctx);
    if (err) {
        log_msg("keys page: picture turned down: %s", problem_message(err));
        char *text = lang_shown(err);
        send_answer(req, 400, text ? text : problem_message(err));
        free(text);
        problem_free(err);
        return;
    }
    send_answer(req, 200, NULL);
    close_soon(kp);
}

/* A person's name and picture. The launcher hears of a change as it's kept; the event "keys" says that the page has done its job. */
static void handle_person(KeysPage *kp, HttpReq *req, int is_post)
{
    if (kp->mode != PAGE_PERSON) {
        send_html(req, 404, "Not found");
        return;
    }
    KeysFormData form;
    memset(&form, 0, sizeof form);
    KeysNote note = { 0, NULL };
    int saved = 0;
    if (is_post) {
        size_t len = 0;
        const char *body = http_req_body(req, &len);
        form_parse(body, len, &form);
        LangProblem *err = http_req_body_large(req) ? problem("The picture is too large")
            : kp->opts.person_save(kp->person, form.mine ? form.mine : "", form.mine_picture ? form.mine_picture : "",
                                   form.name ? form.name : "", form.picture ? form.picture : "", kp->stay, kp->opts.ctx);
        saved = !err;
        note.ok = saved;
        note.text = err ? lang_shown(err) : strdup(tr("Saved. It\xE2\x80\x99s on your TV now."));
        problem_free(err);
    }
    char *form_html = saved ? render_closing() : render_person_form(kp, form.mine, form.name);
    char *html = render_page("Home+", note.text ? &note : NULL, note.text ? 1 : 0, form_html);
    send_html(req, 200, html);
    free(html);
    free(form_html);
    free(note.text);
    form_free(&form);
    if (!saved) return;
    if (kp->opts.emit) kp->opts.emit("keys", kp->opts.ctx);
    close_soon(kp);
}

/* Whoever hasn't the page's link is told so before anything they send is read. The rest of a request may be seconds on
 * its way (a picture), and the TV may open the page for something else meanwhile: it keeps which one it was sent to. */
static void on_http_headers(HttpReq *req, void *ctx)
{
    KeysPage *kp = ctx;
    const char *path = http_req_raw_pathname(req);
    char want[40];
    snprintf(want, sizeof want, "/%s", kp->secret);
    if (kp->secret[0] && const_time_eq(path, strlen(path), want, strlen(want))) http_req_set_mark(req, kp->mode);
    else send_html(req, 404, "Not found");
}

static void on_http_req(HttpReq *req, void *ctx)
{
    KeysPage *kp = ctx;
    PageMode sent_to = (PageMode)http_req_mark(req);
    int is_post = strcmp(http_req_method(req), "POST") == 0;

    if (sent_to == PAGE_WALLPAPER) {
        handle_picture(kp, req, is_post);
        return;
    }

    if (sent_to == PAGE_PERSON) {
        handle_person(kp, req, is_post);
        return;
    }

    if (sent_to == PAGE_EMBY) {
        if (!is_post) {
            if (!kp->emby_suggest_done) {
                if (!waiter_new(kp, req, kp->emby_suggest_gen)) send_html(req, 500, "Error");
                return;
            }
            char *title = lang_fmt_dup(tr("Sign In to %s"), "Emby");
            char *form_html = render_emby_form(kp->emby_suggested ? kp->emby_suggested : "", "");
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
    kp->mode = PAGE_KEYS;
    kp->emby_suggest_done = 0;
    kp->emby_suggest_gen++;
    free(kp->emby_suggested);
    kp->emby_suggested = NULL;
    kp->secret[0] = '\0';
    kp->url[0] = '\0';
}

void keys_person_changed(KeysPage *kp)
{
    if (keys_is_open(kp) && (kp->mode == PAGE_EMBY || kp->mode == PAGE_WALLPAPER)) keys_close(kp);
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

int keys_open_person(KeysPage *kp, const char *id, int stay, LangProblem **out_err)
{
    if (kp) kp->stay = stay;
    if (kp) snprintf(kp->person, sizeof kp->person, "%s", id ? id : "");
    return keys_open(kp, "person", out_err);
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

    kp->mode = !wanted ? PAGE_KEYS
             : strcmp(wanted, "emby") == 0 ? PAGE_EMBY
             : strcmp(wanted, "wallpaper") == 0 && kp->opts.wallpaper_save ? PAGE_WALLPAPER
             : strcmp(wanted, "person") == 0 && kp->opts.person_save ? PAGE_PERSON
             : PAGE_KEYS;
    size_t max_body = kp->mode == PAGE_WALLPAPER ? WALLPAPER_MAX_BYTES : kp->mode == PAGE_PERSON ? KEYS_PERSON_BODY : KEYS_MAX_BODY;
    kp->emby_suggest_gen++;
    free(kp->emby_suggested);
    kp->emby_suggested = NULL;
    if (kp->mode == PAGE_EMBY && kp->opts.emby_suggest) {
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

    if (kp->server) {
        http_server_set_limits(kp->server, max_body, 0, 0);
        return 0;
    }

    if (random_hex(kp->secret, 16) != 0) {
        keys_close(kp);
        if (out_err) *out_err = problem_raw("random token failed");
        return -1;
    }

    HttpServerOpts sopts = {
        .max_body_bytes = max_body,
        .max_header_bytes = 16384,
        .headers_timeout_ms = 10000,
        .request_timeout_ms = KEYS_REQUEST_MS,
        .on_headers = on_http_headers
    };
    int port = env_int("HOMEPLUS_KEYS_PORT", 0);
    kp->server = http_server_start_opts(kp->opts.loop, "0.0.0.0", port, &sopts, on_http_req, kp);
    if (!kp->server) {
        log_msg("keys page %s", strerror(errno));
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

int keys_wallpaper_open(const KeysPage *kp)
{
    return keys_is_open(kp) && kp->mode == PAGE_WALLPAPER;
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
