/* Home+ native: Stremio Origin (tv.stremioorigin.app, github.com/stremio-origin/webos), a Stremio for webOS. OK on a
 * card in its Top Shelf (Stremio's Continue Watching) opens the title there as the app's own Continue Watching card
 * does, by a link the app reads at launch: no pairing (resume_title; the service has the app open it). That link can't
 * say "from the start", but the app's phone remote can: hold OK's Play From Beginning goes through its receiver, once
 * Home+ is paired with it as a phone is. The service opens it and asks for a code, which it shows at the top of its
 * screen; once the owner presses Home, Home+ asks for that code, typed on a row of keys like tvOS's (or with the
 * remote's number keys). The service does the talking (service/src/stremio_origin.c). */
#include <stdio.h>
#include <string.h>

#include "home.h"

#define CODE_DIGITS 4
#define CODE_BOX_W 104
#define CODE_BOX_GAP 24
#define KEY_GAP 12
#define CODE_MS 120000 /* how long its code is good for */

static const char ASK[] = TN("The four digits at the top of Stremio Origin\xE2\x80\x99s screen.");

int is_stremio_origin(const App *a) { return a && !strcmp(a->id, STREMIO_ORIGIN_APP); }

/* The code sheet done with: back to Accounts, where the pairing began, or closed */
static void code_done(void)
{
    if (!S.sheet.open || S.sheet.page != PAGE_SO_CODE) return;
    if (S.sheet.parent) settings_page(S.sheet.parent, S.sheet.parent_index);
    else sheet_dismiss();
}

/* the code sheet: its words (note: what went wrong first), the boxes, the keys under them, and Cancel */
static void code_sheet(const char *note)
{
    char body[600];
    text_fmt(body, sizeof body, "%s%s%s", note ? note : "", note ? "\n" : "", T(ASK));
    sheet_open(T("Enter Stremio Origin\xE2\x80\x99s Code"));
    sheet_body(body);
    S.sheet.wide = 1; /* (room for ten keys) */
    S.sheet.code = 1;
    S.origin_typed[0] = 0;
    S.origin_sending = 0;
    if (S.sheet.n < MAX_SHEET) { /* the keys: an item with no label */
        SheetItem *it = &S.sheet.it[S.sheet.n++];
        memset(it, 0, sizeof *it);
        it->act = ACT_SO_DIGIT;
        it->keypad = 1;
    }
    sheet_add(T("Cancel"), ACT_SO_CANCEL, 0, 0);
    S.sheet.page = PAGE_SO_CODE;
    S.sheet.parent = S.origin_parent;
    S.sheet.parent_index = S.origin_parent_index;
}

/* Play From Beginning on a card in its Top Shelf (id: its title), not paired: Home+ offers to pair, and then plays it
 * from its start (on_origin) */
void origin_offer(const char *id)
{
    const char *name = T("Play From Beginning");
    for (int i = 0; i < S.nrail; i++)
        if (!strcmp(S.rail[i].id, id)) {
            name = S.rail[i].name;
            break;
        }
    sheet_open(name);
    sheet_body(T("Home+ can play it in Stremio Origin from the beginning,\n"
                 "once they\xE2\x80\x99re paired: Stremio Origin shows a code to type here."));
    sheet_add_app(T("Pair With Stremio Origin"), ACT_SO_PAIR, id, 0);
    sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
}

/* The service opens Stremio Origin and asks it for a code (title: the card to play from its start once paired, ""
 * from Accounts); Home+ asks for that code when it's back in front (origin_back) */
void origin_pair(const char *title)
{
    snprintf(S.origin_title, sizeof S.origin_title, "%s", title ? title : "");
    S.origin_pairing = 1;
    S.origin_asked_at = SDL_GetTicks();
    S.origin_parent = S.at_page == PAGE_ACCOUNTS ? PAGE_ACCOUNTS : 0;
    S.origin_parent_index = S.at_index;
    net_post("/api/stremio-origin/pair", "{}", TAG_SO_PAIR);
    S.away = 1;
    toast(T("Opening Stremio Origin\xE2\x80\xA6"), 6000);
}

/* Back in front, a code asked for: the service says whether Stremio Origin shows one (it may still be starting) */
void origin_back(void)
{
    if (S.origin_pairing && !(S.sheet.open && S.sheet.page == PAGE_SO_CODE))
        net_get_json("/api/stremio-origin/status", TAG_SO_STATUS, 0, 0);
}

/* a digit typed: the fourth sends the code */
static void type_digit(int d)
{
    size_t n = strlen(S.origin_typed);
    if (S.origin_sending || n >= CODE_DIGITS) return;
    S.origin_typed[n] = (char)('0' + d);
    S.origin_typed[n + 1] = 0;
    if (n + 1 < CODE_DIGITS) return;
    char body[32];
    snprintf(body, sizeof body, "{\"code\":\"%s\"}", S.origin_typed);
    net_post("/api/stremio-origin/code", body, TAG_SO_CODE);
    S.origin_sending = 1;
}

/* OK on the keys: the focused one's digit */
void origin_type(void) { type_digit((S.origin_key + 1) % 10); }

/* The code sheet's keys: the remote's number keys type, Left and Right move along the keys, and Back takes the last
 * digit away (none typed: gives the pairing up). digit: the key's, or -1. 1 when it was the code sheet's. */
int origin_key(SDL_Keycode k, int digit)
{
    if (!S.sheet.open || S.sheet.page != PAGE_SO_CODE) return 0;
    if (digit >= 0) {
        type_digit(digit);
        return 1;
    }
    if ((k == SDLK_LEFT || k == SDLK_RIGHT) && S.sheet.index >= 0 && S.sheet.index < S.sheet.n &&
        S.sheet.it[S.sheet.index].keypad) {
        int i = S.origin_key + (k == SDLK_RIGHT ? 1 : -1);
        if (i >= 0 && i < 10) S.origin_key = i, snd_play(focus_tick(), focus_x());
        return 1;
    }
    if (is_back(k)) {
        size_t n = strlen(S.origin_typed);
        if (S.origin_sending) return 1;
        if (n) S.origin_typed[n - 1] = 0;
        else origin_cancel();
        return 1;
    }
    return 0;
}

/* Cancel (or Back with nothing typed): the service takes the code off Stremio Origin's screen */
void origin_cancel(void)
{
    net_post("/api/stremio-origin/cancel", "{}", 0);
    S.origin_pairing = S.origin_sending = 0;
    S.origin_title[0] = 0;
    code_done();
}

/* Settings -> Accounts: Unpair. Its titles open it again, as on any Continue Watching card */
void origin_forget(void)
{
    net_post("/api/stremio-origin/forget", "{}", 0);
    S.origin_paired = 0;
    toast(T("Stremio Origin unpaired"), 3000);
    if (S.at_page == PAGE_CONFIRM) settings_page(PAGE_ACCOUNTS, S.at_parent_index);
    else settings_again();
}

/* The service's answers: Stremio Origin opening to show its code; whether it shows one, Home+ back; the code typed */
void on_origin(Result *r)
{
    cJSON *o = r->status == 200 ? cJSON_Parse(r->body) : NULL;
    const char *err = o ? jstr(o, "error") : "";
    int shown = S.sheet.open && S.sheet.page == PAGE_SO_CODE;
    if (r->tag == TAG_SO_PAIR) {
        if (!o || err[0]) {
            S.origin_pairing = 0;
            S.away = 0;
            toast(T("Couldn\xE2\x80\x99t open Stremio Origin"), 3500);
        }
    } else if (r->tag == TAG_SO_STATUS) {
        if (S.origin_pairing && !shown) {
            if (o && (cJSON_IsTrue(cJSON_GetObjectItem(o, "pairing")) || cJSON_IsTrue(cJSON_GetObjectItem(o, "asking")))) {
                code_sheet(NULL);
            } else {
                S.origin_pairing = 0;
                S.origin_title[0] = 0;
                toast(SDL_GetTicks() - S.origin_asked_at > CODE_MS ? T("The code expired. Try again.")
                      : T("Stremio Origin didn\xE2\x80\x99t show a code. Try again."), 5000);
            }
        }
    } else if (o && cJSON_IsTrue(cJSON_GetObjectItem(o, "paired"))) { /* TAG_SO_CODE */
        App *a = app_by_id(STREMIO_ORIGIN_APP);
        S.origin_paired = 1;
        S.origin_pairing = S.origin_sending = 0;
        code_done();
        if (a && S.origin_title[0]) resume_title(a, S.origin_title, 1); /* the card's Play From Beginning, now */
        else toast(T("Stremio Origin paired"), 3000);
        S.origin_title[0] = 0;
    } else if (!strcmp(err, "wrong")) { /* it's still asking: typed again */
        S.origin_sending = 0;
        if (shown) code_sheet(T("That wasn\xE2\x80\x99t it."));
    } else { /* three wrong codes, or no code up any more */
        S.origin_pairing = S.origin_sending = 0;
        S.origin_title[0] = 0;
        code_done();
        toast(!strcmp(err, "locked") ? T("Stremio Origin takes no codes for a minute after three wrong ones.")
              : !strcmp(err, "expired") ? T("The code expired. Try again.") : T("Couldn\xE2\x80\x99t pair with Stremio Origin. Try again."), 5000);
    }
    cJSON_Delete(o);
}

/* The code's boxes, centred in a sheet pw wide at px: the digits typed, and the next one's box ringed */
void draw_code(float px, float pw, float y, Uint8 ca)
{
    static Tex *big[10];
    static int bw[10], bh[10];
    int n = (int)strlen(S.origin_typed);
    float x = px + (pw - (CODE_DIGITS * CODE_BOX_W + (CODE_DIGITS - 1) * CODE_BOX_GAP)) / 2;
    for (int i = 0; i < CODE_DIGITS; i++, x += CODE_BOX_W + CODE_BOX_GAP) {
        r_shape(x, y, CODE_BOX_W, CODE_BOX_H, 24, 12, 12, 16, (Uint8)(95 * ca / 255), 0, 1, 1);
        r_shape(x, y, CODE_BOX_W, CODE_BOX_H, 24, 255, 255, 255, (Uint8)(18 * ca / 255), 0, 1, 1);
        if (i == n && !S.origin_sending) r_shape(x, y, CODE_BOX_W, CODE_BOX_H, 24, 255, 255, 255, (Uint8)(210 * ca / 255), 2.5f, 1, 1);
        int d = i < n ? S.origin_typed[i] - '0' : -1;
        if (d < 0 || d > 9) continue;
        if (!big[d]) {
            char t[2] = { (char)('0' + d), 0 };
            big[d] = text_render(S.f_semi, 64, t, 0, &bw[d], &bh[d]);
        }
        draw_text(big[d], bw[d], bh[d], x + (CODE_BOX_W - bw[d]) / 2.0f, y + (CODE_BOX_H - bh[d]) / 2.0f, (Uint8)(TEXT_STATIC * ca / 255));
    }
}

/* The keys under them, 1 to 0, as tvOS's: the focused one white with a dark digit, as a focused button is */
void draw_keypad(float bx, float y, float bw, int focused, Uint8 a)
{
    static Tex *key[10];
    static int kw[10], kh[10];
    float w = (bw - 9 * KEY_GAP) / 10, rad = 20;
    for (int i = 0; i < 10; i++) {
        float x = bx + i * (w + KEY_GAP);
        int on = focused && i == S.origin_key, d = (i + 1) % 10;
        if (on) {
            r_shadow(x, y, w, SHEET_BH, rad, 18, 8, 0.4f * a / 255);
            r_shape(x, y, w, SHEET_BH, rad, 245, 245, 247, a, 0, 1, 1);
        } else {
            r_shape(x, y, w, SHEET_BH, rad, 12, 12, 16, (Uint8)(95 * a / 255), 0, 1, 1);
            r_shape(x, y, w, SHEET_BH, rad, 255, 255, 255, (Uint8)(18 * a / 255), 0, 1, 1);
        }
        if (!key[d]) {
            char t[2] = { (char)('0' + d), 0 };
            key[d] = text_render(S.f_semi, 36, t, 0, &kw[d], &kh[d]);
        }
        Uint8 c = on ? 28 : 255;
        r_image(key[d], x + (w - kw[d]) / 2.0f, y + (SHEET_BH - kh[d]) / 2.0f, (float)kw[d], (float)kh[d], c, c, on ? 30 : 255,
                on ? a : (Uint8)(TEXT_STATIC * a / 255), 0);
    }
}

/* the key under the pointer on their row, or -1 (between two) */
int keypad_at(float mx)
{
    float bx = S.sheet.px + PAD, w = (S.sheet.pw - 2 * PAD - 9 * KEY_GAP) / 10;
    int i = (int)floorf((mx - bx) / (w + KEY_GAP));
    if (i < 0 || i > 9 || mx - bx - i * (w + KEY_GAP) > w) return -1;
    return i;
}
