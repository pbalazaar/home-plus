/* Home+ native: who's signed in; signing in to Stremio, Jellyfin, Plex, Trakt and YouTube, with a code or a QR code, and to Emby,
 * the keys for TMDB, Trakt and YouTube and a manual Jellyfin server address, entered on a phone. */
#include <stdio.h>
#include <string.h>

#include "home.h"

/* Who's signed in: the service says so from its own config, at once. Stremio's Continue Watching says it too, but with no
 * list kept from last time that waits for Stremio's and Trakt's servers, and as the TV starts, for its network. Asked until
 * it's known, as the layout is. Nobody signs in or out here before that, so the answer taken is never older than a change. */
void accounts_ask(void)
{
    if (!S.accounts_known && !S.people.busy) net_get_json("/api/accounts", TAG_ACCOUNTS, 0, S.people.turn);
}

/* Settings' Accounts, if it's on show, says so: its rows, or the page beside the list. The focus stays on the account it's
 * on: one that's signed in without its app being installed has a row only now. */
void accounts_rows(void)
{
    if (!S.sheet.open || !S.sheet.split) return;
    if (S.sheet.page == PAGE_MAIN && S.sheet.cat_page[S.sheet.cat] == PAGE_ACCOUNTS) settings_page(PAGE_MAIN, S.sheet.cat);
    if (S.sheet.page != PAGE_ACCOUNTS) return;
    int index = S.sheet.index, whose = S.sheet.it[index].arg;
    settings_page(PAGE_ACCOUNTS, index);
    for (int i = 0; i < S.sheet.n; i++)
        if (S.sheet.it[i].arg == whose && i != index) {
            settings_page(PAGE_ACCOUNTS, i);
            break;
        }
}

static int says(const cJSON *o, const char *account, const char *what)
{
    return cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(o, account), what));
}

/* o: every account's state, as /api/accounts gives it, or Stremio's /api/continue ("stremio" is just true or false there) */
void accounts_read(const cJSON *o)
{
    S.rail_stremio = cJSON_IsTrue(cJSON_GetObjectItem(o, "stremio")) || says(o, "stremio", "connected");
    S.trakt_configured = says(o, "trakt", "configured");
    S.trakt_connected = says(o, "trakt", "connected");
    S.src_connected[SRC_STREMIO] = S.rail_stremio || S.trakt_connected;
    for (int src = SRC_JELLYFIN; src < SRC_COUNT; src++) S.src_connected[src] = says(o, SRC_ID[src], "connected");
    S.youtube_configured = says(o, "youtube", "configured");
    S.youtube_connected = says(o, "youtube", "connected");
    S.origin_paired = says(o, "stremioOrigin", "paired");
    int tmdb = says(o, "tmdb", "configured");
    if (tmdb && !S.tmdb_configured) /* just set up: ask again about apps that had nothing */
        for (int i = 0; i < S.napps; i++) if (S.apps[i].feat == 3) S.apps[i].feat = 0;
    S.tmdb_configured = tmdb;
    if (S.accounts_known) return;
    people_read(o);
    S.accounts_known = 1;
    accounts_rows();
}

void on_accounts(Result *r)
{
    if (r->index) { people_answer(r); return; } /* (asked on the event "people") */
    cJSON *o = r->status == 200 && !S.accounts_known && r->generation == S.people.turn ? cJSON_Parse(r->body) : NULL;
    if (o) accounts_read(o);
    cJSON_Delete(o);
}

/* A sign-in's sheet is done: back to the welcome step it came from, or closed */
static void signin_close(void)
{
    if (S.sheet.parent == PAGE_WELCOME) settings_page(PAGE_WELCOME, S.sheet.parent_index);
    else sheet_dismiss();
}

/* Where a sign-in or keys sheet was opened from (or from its retry prompt): Back and Cancel go back there */
static void signin_parent(int *parent, int *index)
{
    if (S.at_page == PAGE_ACCOUNTS || S.at_page == PAGE_WELCOME) {
        *parent = S.at_page;
        *index = S.at_index;
    } else if (S.sheet.open && S.sheet.page == PAGE_CONFIRM &&
               (S.sheet.parent == PAGE_ACCOUNTS || S.sheet.parent == PAGE_WELCOME)) {
        *parent = S.sheet.parent;
        *index = S.sheet.parent_index;
    } else {
        *parent = 0;
        *index = 0;
    }
}

/* Jellyfin couldn't be found or reached: offer the phone page to enter or change its server address */
static void jellyfin_server_sheet(int not_found)
{
    int parent, parent_index;
    signin_parent(&parent, &parent_index);
    sheet_open(not_found ? T("No Jellyfin Server Found") : T("Couldn\xE2\x80\x99t Reach Jellyfin"));
    S.toast_until = SDL_GetTicks(); /* "Looking for your Jellyfin server…": the sheet takes over */
    sheet_body(not_found
        ? T("Home+ couldn\xE2\x80\x99t find a Jellyfin server on this network.\n"
            "You can enter its address from your phone.")
        : T("Home+ couldn\xE2\x80\x99t connect to your Jellyfin server.\n"
            "Check that it\xE2\x80\x99s running, or change its address\n"
            "from your phone."));
    sheet_add(T("Enter Address on Phone"), ACT_KEYS, SRC_JELLYFIN, 0);
    sheet_add(T("Try Again"), ACT_MEDIA_LINK, SRC_JELLYFIN, 0);
    sheet_add(T("Cancel"), ACT_UP, 0, 0);
    S.sheet.page = PAGE_CONFIRM;
    S.sheet.parent = parent, S.sheet.parent_index = parent_index;
}

/* A sign-in starts: the service is asked for its code. What it says about a sign-in comes back with that sign-in's
 * number (the request's generation) and, for Stremio, Jellyfin and Plex, whose it is (its index). One starting ends
 * the one before, and so does its code leaving the screen (sheet_close): what's still on its way about that one is
 * dropped, so it can't mark another account connected, show its code as another's, or start asking again. */
void signin_start(const char *path, int tag, int src) { net_post_for(path, "{}", tag, src, ++S.signin_gen); }

/* While a code is on show, every 3 s: was it approved? (update(), main.c) */
void signin_poll(Uint32 now)
{
    if (S.trakt_poll && (Sint32)(now - S.trakt_poll) >= 0) {
        S.trakt_poll = 0;
        net_get_json("/api/trakt/status", TAG_TRAKT_STATUS, 0, S.signin_gen);
    }
    if (S.youtube_poll && (Sint32)(now - S.youtube_poll) >= 0) {
        S.youtube_poll = 0;
        net_get_json("/api/youtube/status", TAG_YOUTUBE_STATUS, 0, S.signin_gen);
    }
    if (S.media_poll && (Sint32)(now - S.media_poll) >= 0) {
        char path[48];
        S.media_poll = 0;
        snprintf(path, sizeof path, "/api/%s/status", SRC_ID[S.media_poll_src]);
        net_get_json(path, TAG_MEDIA_STATUS, S.media_poll_src, S.signin_gen);
    }
}

/* Stremio, Jellyfin and Plex sign-in: the code to show, and whether it was approved */
void on_media_signin(Result *r)
{
    int src = r->index; /* whose sign-in this is about: the request's, not the one going on now */
    if (r->generation != S.signin_gen || src <= SRC_NONE || src >= SRC_COUNT) return; /* (about one that's over) */
    cJSON *o = r->status == 200 ? cJSON_Parse(r->body) : NULL;
    const char *err = o ? jstr(o, "error") : "";
    cJSON *pend = o ? cJSON_GetObjectItem(o, "pending") : NULL;
    int code_shown = S.sheet.open && S.sheet.page == PAGE_SIGNIN && S.signin_for == src;
    if (o && cJSON_IsTrue(cJSON_GetObjectItem(o, "connected"))) {
        char msg[64];
        text_fmt(msg, sizeof msg, T("%s connected"), SRC_NAME[src]);
        S.media_poll = 0;
        S.src_connected[src] = 1;
        if (src == SRC_STREMIO) S.rail_stremio = 1;
        if (code_shown) signin_close();
        toast(msg, 3000);
        if (want_source() == src) rail_request(src);
    } else if (cJSON_IsObject(pend)) {
        if (r->tag == TAG_MEDIA_LINK) { /* the code, big, with where to enter it */
            int parent, parent_index;
            signin_parent(&parent, &parent_index);
            char title[64];
            text_fmt(title, sizeof title, T("Connect %s"), SRC_NAME[src]);
            sheet_open(title);
            S.toast_until = SDL_GetTicks(); /* "Asking for a code…": the sheet takes over */
            const char *qr = jstr(pend, "qr");
            if (src == SRC_JELLYFIN) {
                sheet_body(T("In any Jellyfin app you\xE2\x80\x99re signed in to, open\n"
                             "Settings \xE2\x86\x92 Quick Connect and enter this code:"));
            } else {
                char body[400];
                text_fmt(body, sizeof body, T("Scan this with your phone, or go to %s\nand enter the code below."), jstr(pend, "url"));
                sheet_body(body);
            }
            if (qr[0]) { /* room for it now; the picture follows */
                S.qr_gen++;
                S.sheet_qr_s = 360;
                net_get_image(qr, TAG_QR, 0, S.qr_gen, 0, 0, 0, PRIO_NOW);
            }
            tex_free(&S.sheet_big);
            S.sheet_big = text_render(S.f_bold, 96, jstr(pend, "code"), 0, &S.sheet_big_w, &S.sheet_big_h);
            sheet_add(T("Cancel"), ACT_UP, 0, 0);
            S.sheet.page = PAGE_SIGNIN;
            S.signin_for = src;
            S.sheet.parent = parent, S.sheet.parent_index = parent_index;
        }
        S.media_poll_src = src;
        S.media_poll = (SDL_GetTicks() + 3000) | 1;
    } else {
        S.media_poll = 0;
        if (code_shown) signin_close();
        if (r->tag == TAG_MEDIA_LINK && src == SRC_JELLYFIN && o && cJSON_IsTrue(cJSON_GetObjectItem(o, "notFound"))) {
            jellyfin_server_sheet(1);
        } else if (r->tag == TAG_MEDIA_LINK && src == SRC_JELLYFIN && r->status != 200) {
            jellyfin_server_sheet(0);
        } else if (err[0]) {
            toast(err, 7000);
        } else if (r->tag == TAG_MEDIA_LINK) {
            toast(T("Couldn\xE2\x80\x99t start the sign-in. Try again."), 5000);
        } else if (code_shown) {
            toast(T("The code expired. Try again."), 5000);
        }
    }
    cJSON_Delete(o);
}

/* Trakt sign-in, the same way */
void on_trakt_signin(Result *r)
{
    if (r->generation != S.signin_gen) return; /* about a sign-in that's over (signin_start) */
    cJSON *o = r->status == 200 ? cJSON_Parse(r->body) : NULL;
    cJSON *pend = o ? cJSON_GetObjectItem(o, "pending") : NULL;
    int code_shown = S.sheet.open && S.sheet_big; /* this sign-in's: a code that leaves the screen ends its sign-in (sheet_close) */
    if (o && cJSON_IsTrue(cJSON_GetObjectItem(o, "connected"))) {
        S.trakt_poll = 0;
        S.trakt_connected = 1;
        if (code_shown) signin_close();
        toast(T("Trakt connected"), 3000);
        rail_request(SRC_STREMIO);
    } else if (cJSON_IsObject(pend)) {
        if (r->tag == TAG_TRAKT_LINK) {
            /* show the code big, like tvOS sign-in screens */
            char title[160];
            text_fmt(title, sizeof title, T("On your phone, go to %s and enter"), jstr(pend, "url"));
            sheet_open(title);
            tex_free(&S.sheet_big);
            S.sheet_big = text_render(S.f_bold, 96, jstr(pend, "code"), 0, &S.sheet_big_w, &S.sheet_big_h);
            if (S.at_page == PAGE_WELCOME) { /* Cancel and Back go back to the welcome step */
                sheet_add(T("Cancel"), ACT_UP, 0, 0);
                S.sheet.page = PAGE_SIGNIN, S.sheet.parent = PAGE_WELCOME, S.sheet.parent_index = S.at_index;
            } else {
                sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
            }
        }
        S.trakt_poll = (SDL_GetTicks() + 3000) | 1;
    } else {
        S.trakt_poll = 0;
        if (code_shown) signin_close();
        if (r->tag == TAG_TRAKT_LINK && !o) toast(T("Trakt isn\xE2\x80\x99t set up yet. The README\xE2\x80\x99s Trakt section says how."), 7000);
        else if (r->tag == TAG_TRAKT_LINK) toast(T("Trakt sign-in didn\xE2\x80\x99t start. Check the Client ID (see README)."), 6000);
        else if (code_shown) toast(T("The code expired. Try again."), 5000);
    }
    cJSON_Delete(o);
}

/* YouTube sign-in: Google's code, entered on a phone at google.com/device (Google's device flow; the service
 * asks Google whether it was, and the launcher asks the service) */
void on_youtube_signin(Result *r)
{
    if (r->generation != S.signin_gen) return; /* about a sign-in that's over (signin_start) */
    cJSON *o = r->status == 200 ? cJSON_Parse(r->body) : NULL;
    const char *err = o ? jstr(o, "error") : "";
    cJSON *pend = o ? cJSON_GetObjectItem(o, "pending") : NULL;
    int code_shown = S.sheet.open && S.sheet.page == PAGE_SIGNIN && S.signin_for == ACCOUNT_YOUTUBE;
    if (o) {
        S.youtube_configured = cJSON_IsTrue(cJSON_GetObjectItem(o, "configured"));
        S.youtube_connected = cJSON_IsTrue(cJSON_GetObjectItem(o, "connected"));
    }
    if (o && S.youtube_connected) {
        S.youtube_poll = 0;
        if (code_shown) signin_close();
        toast(T("YouTube connected"), 3000);
        /* its Top Shelf: your subscriptions, once the service has them (it says so: the "featured" event) */
        for (int i = 0; i < S.napps; i++) if (S.apps[i].feat) S.apps[i].feat_refresh = 1;
    } else if (cJSON_IsObject(pend)) {
        if (r->tag == TAG_YOUTUBE_LINK) { /* the code, big, with where to enter it */
            sheet_open(T("Connect YouTube"));
            S.toast_until = SDL_GetTicks(); /* "Asking Google for a code…": the sheet takes over */
            char body[400];
            text_fmt(body, sizeof body, T("On your phone or computer, go to %s\nand enter this code:"), jstr(pend, "url"));
            sheet_body(body);
            tex_free(&S.sheet_big);
            S.sheet_big = text_render(S.f_bold, 96, jstr(pend, "code"), 0, &S.sheet_big_w, &S.sheet_big_h);
            sheet_add(T("Cancel"), ACT_UP, 0, 0);
            S.sheet.page = PAGE_SIGNIN;
            S.signin_for = ACCOUNT_YOUTUBE;
            if (S.at_page == PAGE_ACCOUNTS) /* Cancel goes back there */
                S.sheet.parent = S.at_page, S.sheet.parent_index = S.at_index;
        }
        S.youtube_poll = (SDL_GetTicks() + 3000) | 1;
    } else {
        S.youtube_poll = 0;
        if (code_shown) signin_close();
        if (err[0]) toast(err, 7000);
        else if (r->tag == TAG_YOUTUBE_LINK) toast(T("Couldn\xE2\x80\x99t start the sign-in. Try again."), 5000);
        else if (code_shown) toast(T("The code expired. Try again."), 5000);
    }
    cJSON_Delete(o);
}

int source_installed(int src)
{
    for (int i = 0; i < S.napps; i++)
        if (media_source(&S.apps[i]) == src) return 1;
    return 0;
}

int stremio_installed(void) { return source_installed(SRC_STREMIO); }

/* TMDB's, Trakt's and YouTube's keys, Emby's sign-in, or a wallpaper: the service's page for them is open, on the local network.
 * Its link, as a QR code (only: the address itself is long and unreadable):
 * the phone enters them there, and the service says when they're in (the "keys" event). */
void on_keys(Result *r)
{
    cJSON *o = r->status == 200 ? cJSON_Parse(r->body) : NULL;
    if (!o || !cJSON_IsTrue(cJSON_GetObjectItem(o, "open"))) {
        char msg[400];
        const char *why = o ? jstr(o, "errorText") : "";
        if (S.keys_for == KEYS_WALLPAPER || S.keys_for == KEYS_PERSON) /* (their pages have no keys: the service's reason, as it says it) */
            text_fmt(msg, sizeof msg, "%s", why[0] ? why : T("Couldn\xE2\x80\x99t open the page for your phone"));
        else if (why[0]) text_fmt(msg, sizeof msg, T("Couldn\xE2\x80\x99t open the keys page: %s"), why);
        else text_fmt(msg, sizeof msg, "%s", T("Couldn\xE2\x80\x99t open the keys page"));
        toast(msg, 6000);
        cJSON_Delete(o);
        return;
    }
    cJSON_Delete(o);
    int parent, parent_index;
    signin_parent(&parent, &parent_index);
    if (S.keys_for == KEYS_WALLPAPER) { /* a picture for the wallpaper, or an album (wallpaper.c): Cancel and Back go back to its row */
        parent = PAGE_DISPLAY;
        parent_index = S.at_page == PAGE_CONFIRM ? S.at_parent_index : S.at_index;
        sheet_open(T("Send a Picture from Your Phone"));
        sheet_body(T("Scan this with your phone, on the same network as the TV,\n"
                     "and choose a picture, or paste an Immich album\xE2\x80\x99s share link."));
    } else if (S.keys_for == KEYS_PERSON) { /* (people.c) */
        parent = S.at_page, parent_index = S.at_index;
        sheet_open(S.people.open[0] ? T("Name and Picture") : T("Add Profile"));
        sheet_body(T("Scan this with your phone, on the same network as the TV,\nand type a name. You can add a picture too."));
    } else if (S.keys_for == SRC_EMBY) {
        char title[64];
        text_fmt(title, sizeof title, T("Connect %s"), SRC_NAME[SRC_EMBY]);
        sheet_open(title);
        sheet_body(T("Scan this with your phone, on the same network as the TV,\n"
                     "and sign in to your Emby server."));
    } else {
        sheet_open(S.keys_for == SRC_JELLYFIN ? T("Jellyfin Server Address") : T("Add Keys on Your Phone"));
        sheet_body(S.keys_for == SRC_JELLYFIN
            ? T("Scan this with your phone, on the same network as the TV,\n"
                "and enter your Jellyfin server\xE2\x80\x99s address.")
            : T("Scan this with your phone, on the same network as the TV,\n"
                "to add keys for TMDB, Trakt, YouTube or a Jellyfin server."));
    }
    S.qr_gen++;
    S.sheet_qr_s = 360;
    net_get_image("/api/keys/qr", TAG_QR, 0, S.qr_gen, 0, 0, 0, PRIO_NOW);
    sheet_add(T("Cancel"), ACT_UP, 0, 0);
    S.sheet.page = PAGE_KEYS; /* Cancel and Back close the page, and go back to where it was opened */
    S.sheet.parent = parent, S.sheet.parent_index = parent_index;
}

/* the keys are in (or the page closed): TMDB's popular titles, Trakt's, YouTube's and Jellyfin's sign-ins can go ahead,
 * and Emby's is done */
void on_keys_status(Result *r)
{
    cJSON *o = r->status == 200 && r->generation == S.people.turn ? cJSON_Parse(r->body) : NULL;
    if (!o) return;
    int tmdb = cJSON_IsTrue(cJSON_GetObjectItem(o, "tmdb")), trakt = cJSON_IsTrue(cJSON_GetObjectItem(o, "trakt"));
    int youtube = cJSON_IsTrue(cJSON_GetObjectItem(o, "youtube")), jellyfin = cJSON_IsTrue(cJSON_GetObjectItem(o, "jellyfin"));
    int emby = cJSON_IsTrue(cJSON_GetObjectItem(o, "emby"));
    cJSON_Delete(o);
    int had_tmdb = S.tmdb_configured, had_trakt = S.trakt_configured, had_youtube = S.youtube_configured;
    if (tmdb && !S.tmdb_configured) /* just set up: ask again about apps that had nothing */
        for (int i = 0; i < S.napps; i++) if (S.apps[i].feat == 3) S.apps[i].feat = 0;
    S.tmdb_configured = tmdb;
    S.trakt_configured = trakt;
    S.youtube_configured = youtube;
    if (emby && !S.src_connected[SRC_EMBY] && want_source() == SRC_EMBY) rail_request(SRC_EMBY); /* just signed in */
    S.src_connected[SRC_EMBY] = emby;
    if (S.sheet.open && S.sheet.page == PAGE_KEYS && S.keys_for != KEYS_WALLPAPER && S.keys_for != KEYS_PERSON) { /* (theirs close on the events "wallpaper" and "people") */
        int jf_saved = S.keys_for == SRC_JELLYFIN && jellyfin && tmdb == had_tmdb && trakt == had_trakt && youtube == had_youtube;
        const char *said = jf_saved ? T("Jellyfin server saved") : T("Keys saved");
        char connected[64];
        if (S.keys_for == SRC_EMBY) {
            text_fmt(connected, sizeof connected, T("%s connected"), SRC_NAME[SRC_EMBY]);
            said = connected;
        }
        S.keys_for = SRC_NONE;
        if (S.sheet.parent) settings_page(S.sheet.parent, S.sheet.parent_index); /* its row says so now */
        else sheet_dismiss();
        toast(said, 3000);
    }
}

/* the keys sheet goes without them: the page needn't stay open on the network */
void keys_close(void) { net_post("/api/keys/close", "{}", 0); }
