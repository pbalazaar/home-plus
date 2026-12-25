/* Home+ native: sheets: the menus that grow out of the button that opened them, and shrink back into it. */
#include <math.h>
#include <string.h>

#include "home.h"

void sheet_close(void)
{
    design_clear();
    if (S.sheet_big || S.sheet.page == PAGE_SIGNIN) S.signin_gen++; /* a sign-in's code goes: that sign-in is over here (accounts.c) */
    tex_free(&S.sheet.title);
    tex_free(&S.sheet_big);
    tex_free(&S.sheet_qr);
    S.sheet_qr_s = 0;
    S.media_poll = 0;
    for (int i = 0; i < S.sheet.nbody; i++) tex_free(&S.sheet.body[i]);
    S.sheet.nbody = 0;
    S.sheet.locked = 0;
    S.trakt_poll = 0;
    S.youtube_poll = 0;
    tex_free(&S.sheet.ptitle);
    tex_free(&S.sheet.psub);
    for (int c = 0; c < S.sheet.ncat; c++) tex_free(&S.sheet.cat_tex[c]);
    S.sheet.ncat = S.sheet.split = S.sheet.side = 0;
    for (int i = 0; i < S.sheet.n; i++) {
        tex_free(&S.sheet.it[i].tex);
        tex_free(&S.sheet.it[i].val);
        tex_free(&S.sheet.it[i].desc);
        memset(&S.sheet.it[i], 0, sizeof S.sheet.it[i]);
    }
    S.sheet.open = 0;
    S.sheet.n = 0;
    S.sheet.page = S.sheet.parent = S.sheet.parent_index = S.sheet.wide = S.sheet.code = 0;
}

/* Closes the sheet the way it opened: its glass shrinks back into the button. */
void sheet_dismiss(void)
{
    if (S.sheet.open && S.sheet.pw > 0 && !S.reduce_motion) {
        S.ghost.on = 1;
        S.ghost.t = S.sheet.t > 1 ? 1 : S.sheet.t;
        S.ghost.tv = 0;
        S.ghost.fx = S.sheet.fx; S.ghost.fy = S.sheet.fy; S.ghost.fw = S.sheet.fw; S.ghost.fh = S.sheet.fh;
        S.ghost.px = S.sheet.px; S.ghost.py = S.sheet.py; S.ghost.pw = S.sheet.pw; S.ghost.ph = S.sheet.ph;
        S.ghost.pr = S.sheet.pr;
    }
    sheet_close();
}

void sheet_open(const char *title)
{
    int was_open = S.sheet.open || S.ghost.on; /* replacing a sheet (even one just closing): no morph */
    S.ghost.on = 0;
    sheet_close();
    if (was_open) {
        S.sheet.t = 1; /* swapping one sheet for another: no morph */
        S.sheet.tv = 0;
    } else {
        S.sheet.t = S.sheet.tv = 0;
        focus_rect(&S.sheet.fx, &S.sheet.fy, &S.sheet.fw, &S.sheet.fh);
    }
    if (S.reduce_motion) S.sheet.t = 1, S.sheet.tv = 0; /* appears in place, no growing */
    S.sheet.open = 1;
    S.sheet.index = S.sheet.first = 0;
    S.sheet.scroll = S.sheet.scroll_v = 0;
    text_fmt(S.sheet.heading, sizeof S.sheet.heading, "%s", title);
    S.sheet.title = text_render(S.f_semi, S.large_text ? 38 : SHEET_TITLE_PX, title, 900, &S.sheet.tw, &S.sheet.th);
}

/* A button, its label within max_w (a row's: what its value leaves, settings.c) */
void sheet_add_w(const char *label, Action act, int arg, int destructive, int max_w)
{
    if (S.sheet.n >= MAX_SHEET) return;
    SheetItem *it = &S.sheet.it[S.sheet.n++];
    text_fmt(it->spoken, sizeof it->spoken, "%s", label);
    it->act = act;
    it->arg = arg;
    it->destructive = destructive;
    it->id[0] = 0; /* (sheet_add_app's, or none: not the last sheet's) */
    it->tex = text_render(S.f_medium, ROW_PX, label, max_w, &it->w, &it->h);
}

void sheet_add(const char *label, Action act, int arg, int destructive)
{
    sheet_add_w(label, act, arg, destructive, 600);
}

/* A choice in a list, ticked on the right if it's the one that's on (id: what it picks, or NULL). Its label is centred
 * like the rest, in the room the tick leaves on both sides. */
void sheet_add_choice(const char *label, Action act, int arg, const char *id, int on)
{
    static int tick;
    if (!tick) tick = text_width(S.f_medium, SHEET_BUTTON_PX, "\xE2\x9C\x93");
    int n = S.sheet.n, room = (S.sheet.wide ? 900 : SHEET_W) - 2 * PAD - 2 * (36 + tick + 12); /* (draw_row) */
    sheet_add_w(label, act, arg, 0, room < 600 ? room : 600);
    if (S.sheet.n == n) return;
    S.sheet.it[n].check = on;
    if (id) copy_id(S.sheet.it[n].id, id);
}

/* A button for one app: by its id, not its place in S.apps, which a new app list rebuilds while the
 * sheet is open (a relaunch, or the list after a deletion) */
void sheet_add_app(const char *label, Action act, const char *id, int destructive)
{
    int n = S.sheet.n;
    sheet_add(label, act, 0, destructive);
    if (S.sheet.n > n) copy_id(S.sheet.it[n].id, id);
}

/* A few lines of explanation under the sheet's title: each paragraph (they're split at '\n') wrapped at 900 px, in
 * SHEET_BODY_LINES lines at most, the last with an ellipsis if its paragraph goes on. */
void sheet_body(const char *text)
{
    char para[2048], line[300];
    const char *p = text;
    int start = S.sheet.nbody, cut = 0;
    text_note_hold(1);
    while (*p && S.sheet.nbody < SHEET_BODY_LINES) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n >= sizeof para) { /* (cut between two characters) */
            n = sizeof para - 1;
            while (n && ((unsigned char)p[n] & 0xC0) == 0x80) n--;
        }
        memcpy(para, p, n);
        para[n] = 0;
        const char *q = para;
        do {
            int i = S.sheet.nbody++;
            q = text_wrap(S.f_medium, SHEET_BODY_PX, 900, q, line, sizeof line, i == SHEET_BODY_LINES - 1);
            if (text_width(S.f_medium, SHEET_BODY_PX, line) - 4 > 900) cut = 1;
            S.sheet.body[i] = text_render(S.f_medium, SHEET_BODY_PX, line, 900, &S.sheet.bw[i], &S.sheet.bh[i]);
        } while (*q && S.sheet.nbody < SHEET_BODY_LINES);
        if (*q) cut = 1;
        p = e ? e + 1 : p + strlen(p);
    }
    if (*p) cut = 1;
    text_note_hold(0);
    if (text && *text && start < SHEET_BODY_LINES)
        text_note_wrap(S.f_medium, SHEET_BODY_PX, 900, SHEET_BODY_LINES - start, cut, text);
}

/* Cancel and the bulk actions after a list stay put while a long list scrolls. */
int sheet_footer(void)
{
    int k = 0;
    while (k < S.sheet.n) {
        Action a = S.sheet.it[S.sheet.n - 1 - k].act;
        if (a != ACT_CANCEL && a != ACT_UNHIDE_ALL && a != ACT_LANGUAGE_REPORT) break;
        k++;
    }
    return k;
}

static float sheet_body_h(void)
{
    float h = 0;
    for (int i = 0; i < S.sheet.nbody; i++) h += S.sheet.bh[i] + 6;
    return h ? h + 18 : 0;
}

float sheet_head(void)
{
    return PAD + S.sheet.th + 24 + sheet_body_h() + (S.sheet_qr_s ? S.sheet_qr_s + 24 : 0) + (S.sheet_big ? S.sheet_big_h + 24 : 0) +
           (S.sheet.code ? CODE_BOX_H + 24 : 0);
}

/* List rows on screen: all of them when they fit, else as many as fit above the
 * footer in a panel no taller than the safe area. */
int sheet_rows(int nfoot)
{
    if (S.sheet.split) return split_rows();
    int fit = (int)((H - 2 * SAFE_Y - sheet_head() - PAD + SHEET_GAP) / (SHEET_BH + SHEET_GAP)) - nfoot;
    int nlist = S.sheet.n - nfoot;
    return nlist < fit ? nlist : fit < 1 ? 1 : fit;
}

/* A button, or a Settings row (BH tall, corners rad): stepper, its value between ‹ and › (Left and Right change it) */
static void draw_row(const SheetItem *it, int focused, float bx, float y, float bw, float BH, float rad, float k, Uint8 ca, int stepper)
{
    static const Uint8 RED[2][3] = { { RED_ON_GLASS }, { RED_ON_WHITE } };
    Uint8 a = (Uint8)(ca * k);
    if (it->keypad) { /* the code sheet's keys (origin.c) */
        draw_keypad(bx, y, bw, focused, a);
        return;
    }
    /* Settings rows (a value or a page): label on the left, value and › on the right */
    int row = it->val || it->chevron || it->swatches || it->desc;
    float tx = row ? bx + 36 : bx + (bw - it->w) / 2, ty = y + (BH - it->h) / 2;
    if (it->desc) ty = y + (BH - it->h - it->dh) / 2; /* the name, and its line under it */
    Uint8 lr, lg, lb, la;
    if (focused) { /* tvOS: the focused button turns opaque white with a dark label */
        r_shadow(bx, y, bw, BH, rad, 18, 8, 0.4f * a / 255);
        r_shape(bx, y, bw, BH, rad, 245, 245, 247, a, 0, 1, 1);
        lr = 28, lg = 28, lb = 30;
        la = a;
    } else { /* dark under the light glass: the label reads over white tiles too */
        r_shape(bx, y, bw, BH, rad, 12, 12, 16, (Uint8)(95 * a / 255), 0, 1, 1);
        r_shape(bx, y, bw, BH, rad, 255, 255, 255, (Uint8)(18 * a / 255), 0, 1, 1);
        lr = lg = lb = 255;
        la = (Uint8)(TEXT_STATIC * a / 255);
    }
    if (focused && S.strong_focus) {
        r_shape(bx - 8, y - 8, bw + 16, BH + 16, rad + 8, 0, 0, 0, a, 8, 1, 1);
        r_shape(bx - 10, y - 10, bw + 20, BH + 20, rad + 10, 255, 255, 255, a, 4, 1, 1);
    }
    if (!focused && S.high_contrast) r_shape(bx, y, bw, BH, rad, 34, 40, 53, a, 0, 1, 1);
    if (it->symbol) {
        r_image(it->symbol, bx + 32, y + BH / 2 - 17, 34, 34, lr, lg, lb, la, 0);
        tx += 52;
    }
    if (it->destructive) lr = RED[!!focused][0], lg = RED[!!focused][1], lb = RED[!!focused][2];
    r_image(it->tex, tx, ty, (float)it->w, (float)it->h, lr, lg, lb, la, 0);
    if (it->desc) {
        Uint8 c = focused ? 88 : 255;
        r_image(it->desc, tx, ty + it->h, (float)it->dw, (float)it->dh, c, c, focused ? 94 : 255,
                (Uint8)(focused ? a : TEXT_SECONDARY * a / 255), 0);
    }
    if (it->check) { /* the choice that's on: a tick on the right, in its label's colour */
        static Tex *tick;
        static int kw, kh;
        if (!tick) tick = text_render(S.f_medium, SHEET_BUTTON_PX, "\xE2\x9C\x93", 0, &kw, &kh);
        r_image(tick, bx + bw - 36 - kw, y + (BH - kh) / 2, (float)kw, (float)kh, lr, lg, lb, la, 0);
    }
    if (!row) return;
    if (it->swatches) { /* the colour that's on ringed, in the label's colour */
        for (int i = 0; i < NTINTS; i++) {
            float cx = swatch_x(bx, bw, i), cy = y + BH / 2, d = SWATCH_D;
            const Uint8 *c = TINTS[i].rgb;
            r_shape(cx - d / 2, cy - d / 2, d, d, d / 2, c[0], c[1], c[2], a, 0, 1, 1);
            if (i == S.icon_tint) r_shape(cx - d / 2 - 6, cy - d / 2 - 6, d + 12, d + 12, d / 2 + 6, lr, lg, lb, a, 2.5f, 1, 1);
        }
        return;
    }
    float right = bx + bw - 36;
    if (stepper && it->val) { /* ‹ value ›: Left and Right change it */
        static Tex *prev, *next;
        static int aw, ah;
        if (!prev) prev = text_render(S.f_semi, 34, "\xE2\x80\xB9", 0, &aw, &ah), next = text_render(S.f_semi, 34, "\xE2\x80\xBA", 0, &aw, &ah);
        Uint8 c = focused ? 120 : 255, ca2 = (Uint8)(focused || S.high_contrast ? a : (COMPACT_ROWS ? 215 : TEXT_TERTIARY) * a / 255);
        r_image(next, right - aw, y + (BH - ah) / 2 - 2, (float)aw, (float)ah, c, c, focused ? 126 : 255, ca2, 0);
        right -= aw + 16;
        r_image(prev, right - it->vw - 16 - aw, y + (BH - ah) / 2 - 2, (float)aw, (float)ah, c, c, focused ? 126 : 255, ca2, 0);
    }
    if (it->chevron) {
        static Tex *chev;
        static int cw, ch;
        if (!chev) chev = text_render(S.f_semi, 34, "\xE2\x80\xBA", 0, &cw, &ch);
        Uint8 c = focused ? 120 : 255;
        r_image(chev, right - cw, y + (BH - ch) / 2 - 2, (float)cw, (float)ch, c, c, focused ? 126 : 255, (Uint8)(focused || S.high_contrast ? a : (COMPACT_ROWS ? 215 : TEXT_TERTIARY) * a / 255), 0);
        right -= cw + 14;
    }
    if (it->val) {
        Uint8 c = focused ? 88 : 255;
        r_image(it->val, right - it->vw, y + (BH - it->vh) / 2, (float)it->vw, (float)it->vh, c, c, focused ? 94 : 255,
                (Uint8)(focused || S.high_contrast ? a : (COMPACT_ROWS ? 215 : TEXT_TERTIARY) * a / 255), 0);
    }
}

void draw_sheet_button(const SheetItem *it, int focused, float bx, float y, float bw, float k, Uint8 ca)
{
    draw_row(it, focused, bx, y, bw, SHEET_BH, SHEET_BH / 2, k, ca, settings_steps(it->act));
}

/* ---- Settings, in two panes: its pages on the left, the one on show on the right */

static float split_x(void) { return S.sheet.px + SIDE_W + PAD; }

/* the top of the rows on the right: under the page's name, its line and its words */
float split_list_top(void)
{
    float y = S.sheet.py + PAD + S.sheet.pth + 8 + S.sheet.psh + 28;
    for (int i = 0; i < S.sheet.nbody; i++) y += S.sheet.bh[i] + 6;
    return S.sheet.nbody ? y + 18 : y;
}

static Tex *split_hint(int *w, int *h)
{
    static Tex *t[3];
    static int tw[3], th[3];
    static unsigned seen; /* (made again in another language) */
    static const char *const text[3] = {
        TN("OK or \xE2\x86\x92 opens  \xC2\xB7  Back closes Settings"),
        TN("\xE2\x86\x90 \xE2\x86\x92 change  \xC2\xB7  Back returns to the list"),
        TN("OK selects  \xC2\xB7  Back returns to the list"),
    };
    int k = S.sheet.side ? 0 : S.sheet.n && settings_steps(S.sheet.it[S.sheet.index].act) ? 1 : 2;
    if (lang_stale(&seen))
        for (int i = 0; i < 3; i++) tex_free(&t[i]);
    if (!t[k]) t[k] = text_render(S.f_medium, SPLIT_HINT_PX, T(text[k]), SPLIT_W - SIDE_W - 2 * PAD, &tw[k], &th[k]);
    *w = tw[k], *h = th[k];
    return t[k];
}

/* The first row explains the selection. A divider separates each button group.
 * The pointer uses the same geometry. Larger text uses evenly spaced rows. */
static int divider(int i)
{
    if (S.large_text || !COMPACT_ROWS || i < 1 || i >= S.sheet.n) return 0;
    if (!REMOTE_ROWS) return i == 1 ? 20 : 0;
    return i == S.sheet.n - 4 || i == S.sheet.n - 2 ? 24 : 0;
}

float split_height(int i)
{
    if (!S.large_text && COMPACT_ROWS && !i) return REMOTE_ROWS ? 96 : 92;
    return SET_ROW;
}

static float extra_space(int i)
{
    if (S.large_text || !COMPACT_ROWS || !i) return 0;
    float extra = split_height(0) - SET_ROW;
    for (int j = 1; j <= i; j++) extra += divider(j);
    return extra;
}

float split_row_y(int i)
{
    return S.sheet.ly + (i - S.sheet.scroll) * (SET_ROW + SET_GAP) + extra_space(i);
}

/* rows on screen on the right: as many as fit above the hint */
int split_rows(void)
{
    int hw, hh;
    split_hint(&hw, &hh);
    float bottom = (H - SPLIT_H) / 2.0f + SPLIT_H - PAD - hh - 20;
    int fit = (int)((bottom - split_list_top() - extra_space(S.sheet.n) + SET_GAP) / (SET_ROW + SET_GAP));
    return S.sheet.n < fit ? S.sheet.n : fit < 1 ? 1 : fit;
}

static void draw_split(float px, float py, float pw, float ph, Uint8 ca)
{
    (void)pw;
    /* the list of pages, under Settings' name */
    draw_text(S.sheet.title, S.sheet.tw, S.sheet.th, px + PAD + 24, py + PAD, (Uint8)(TEXT_STATIC * ca / 255));
    float cx = px + PAD, cw = SIDE_W - PAD - PAD / 2, cy = py + PAD + S.sheet.th + 32;
    for (int c = CAT_FIRST; c < S.sheet.ncat && (!S.large_text || c < CAT_FIRST + 8); c++, cy += CAT_H + SPLIT_CAT_GAP) {
        int focused = S.sheet.side && c == S.sheet.cat;
        Uint8 l = 255, la = (Uint8)(TEXT_STATIC * ca / 255);
        if (focused) {
            r_shadow(cx, cy, cw, CAT_H, CAT_H / 2, 18, 8, 0.4f * ca / 255);
            r_shape(cx, cy, cw, CAT_H, CAT_H / 2, 245, 245, 247, ca, 0, 1, 1);
            l = 28, la = ca;
        } else if (c == S.sheet.cat) { /* the page on show, while focus is in it */
            if (S.high_contrast) {
                r_shape(cx, cy, cw, CAT_H, 32, 50, 67, 93, ca, 0, 1, 1);
                r_shape(cx, cy, cw, CAT_H, 32, 185, 210, 240, ca, 2, 1, 1);
            } else r_shape(cx, cy, cw, CAT_H, CAT_H / 2, 255, 255, 255, (Uint8)(34 * ca / 255), 0, 1, 1);
        }
        const float is = 34;
        r_image(cc_glyph(S.sheet.cat_icon[c], 0), cx + 24, cy + (CAT_H - is) / 2, is, is, l, l, l, la, 0);
        r_image(S.sheet.cat_tex[c], cx + 24 + is + 18, cy + (CAT_H - S.sheet.cat_h[c]) / 2, (float)S.sheet.cat_w[c],
                (float)S.sheet.cat_h[c], l, l, l, la, 0);
    }
    if (S.large_text && S.sheet.ncat > 8) {
        float top = py + PAD + S.sheet.th + 32, track = 8 * (CAT_H + SPLIT_CAT_GAP) - SPLIT_CAT_GAP;
        r_shape(px + SIDE_W - 14, top + track * CAT_FIRST / S.sheet.ncat, 6, track * 8 / S.sheet.ncat, 3,
                255, 255, 255, (Uint8)((S.high_contrast ? 255 : 140) * ca / 255), 0, 1, 1);
    }
    r_shape(px + SIDE_W, py + PAD, 2, ph - 2 * PAD, 1, 255, 255, 255, (Uint8)(26 * ca / 255), 0, 1, 1);
    /* the page on show: its name, a line on it, its words, its rows */
    float x = split_x(), w = px + pw - PAD - x, y = py + PAD;
    draw_text(S.sheet.ptitle, S.sheet.ptw, S.sheet.pth, x, y, (Uint8)(TEXT_STATIC * ca / 255));
    y += S.sheet.pth + 8;
    draw_text(S.sheet.psub, S.sheet.psw, S.sheet.psh, x, y, (Uint8)(TEXT_SECONDARY * ca / 255));
    y += S.sheet.psh + 28;
    for (int i = 0; i < S.sheet.nbody; i++) {
        draw_text(S.sheet.body[i], S.sheet.bw[i], S.sheet.bh[i], x, y, (Uint8)(TEXT_SECONDARY * ca / 255));
        y += S.sheet.bh[i] + 6;
    }
    int rows = split_rows();
    y = split_list_top();
    S.sheet.lx = x, S.sheet.ly = y, S.sheet.lw = w;
    float step = SET_ROW + SET_GAP, list_h = rows * step + extra_space(rows);
    float more_above = fminf(fmaxf(S.sheet.scroll, 0), 1), more_below = fminf(fmaxf(S.sheet.n - rows - S.sheet.scroll, 0), 1);
    for (int i = 0; i < S.sheet.n; i++) {
        float ry = split_row_y(i), height = split_height(i);
        float out = fmaxf(y - ry, ry + height - (y + list_h - SET_GAP));
        float k = 1 - fmaxf(out, 0) / (SET_ROW * 0.6f);
        if (k <= 0) continue;
        float top = fminf(fmaxf((ry - y) / step, 0), 1), bottom = fminf(fmaxf((y + list_h - SET_GAP - ry - height) / step, 0), 1);
        int focused = !S.sheet.side && i == S.sheet.index;
        if (!focused && !S.high_contrast) { /* (as in a sheet's list, below: the row in focus is drawn in full) */
            k *= 1 - 0.55f * more_above * (1 - top);
            k *= 1 - 0.55f * more_below * (1 - bottom);
        }
        const SheetItem *it = &S.sheet.it[i];
        if (divider(i)) r_shape(x+18, ry-(divider(i)+SET_GAP)/2, w-36, 2, 1, 255,255,255,48,0,1,1);
        draw_row(it, focused, x, ry, w, height, 28, k, ca, settings_steps(it->act));
    }
    int hw, hh;
    Tex *hint = split_hint(&hw, &hh);
    if (S.sheet.n > rows) {
        float track = list_h - SET_GAP;
        r_shape(x + w + 16, y + track * S.sheet.scroll / S.sheet.n, 6, track * rows / S.sheet.n, 3, 255, 255, 255, ca, 0, 1, 1);
    }
    if (!S.hide_hints && !design_hint(x, py + ph - PAD - hh / 2, ca))
        draw_text(hint, hw, hh, x, py + ph - PAD - hh, (Uint8)(TEXT_TERTIARY * ca / 255));
}

void draw_sheet(void)
{
    if (!S.sheet.open || design_draw()) return;
    float t = S.sheet.t, tc = t < 0 ? 0 : t > 1 ? 1 : t;
    r_fill(0, 0, 0, (Uint8)(80 * tc));
    const float BH = SHEET_BH, BGAP = SHEET_GAP, rad = S.sheet.split ? 28 + PAD : BH / 2 + PAD; /* corners concentric with the buttons */
    float big = S.sheet_big ? S.sheet_big_h + 24 : 0;
    int nfoot = sheet_footer(), nlist = S.sheet.n - nfoot, rows = sheet_rows(nfoot);
    float pw = S.sheet.wide ? 900 : SHEET_W; /* Settings: room for a label and its value */
    if (S.sheet.tw + 2 * PAD > pw) pw = S.sheet.tw + 2 * PAD;
    for (int i = 0; i < S.sheet.nbody; i++) if (S.sheet.bw[i] + 2 * PAD > pw) pw = S.sheet.bw[i] + 2 * PAD;
    if (S.sheet_big && S.sheet_big_w + 4 * PAD > pw) pw = S.sheet_big_w + 4 * PAD; /* a sign-in code, with room around it */
    float ph = sheet_head() + (rows + nfoot) * (BH + BGAP) - (S.sheet.n ? BGAP : 24) + PAD;
    if (S.sheet.split) pw = SPLIT_W, ph = SPLIT_H;
    else if (S.sheet.page == PAGE_FOLDER_VIEW) folder_grid_size(&pw, &ph);
    float px = (W - pw) / 2, py = (H - ph) / 2;
    S.sheet.px = px; S.sheet.py = py; S.sheet.pw = pw; S.sheet.ph = ph; S.sheet.pr = rad;
    /* grows out of the button it came from on a spring, and its lensing
     * materialises as it does (Apple: glass appears by bending light) */
    float gx = S.sheet.fx + (px - S.sheet.fx) * t, gy = S.sheet.fy + (py - S.sheet.fy) * t;
    float gw = S.sheet.fw + (pw - S.sheet.fw) * t, gh = S.sheet.fh + (ph - S.sheet.fh) * t;
    float r0 = fminf(S.sheet.fw, S.sheet.fh) / 2, gr = r0 + (rad - r0) * t;
    if (gw < 1 || gh < 1) return;
    glass_shadow(gx, gy, gw, gh, gr, 60, 24, 0.45f * tc);
    /* tinted dark like tvOS menus: bright tiles behind it stay quiet under the text */
    Glass g = { gx, gy, gw, gh, gr, 1, tc, -0.6f, -0.8f, 0, 1, SHEET_TINT };
    if (S.high_contrast) {
        r_shape(gx, gy, gw, gh, gr, 8, 11, 16, 255, 0, 1, 1);
        r_shape(gx, gy, gw, gh, gr, 255, 255, 255, 255, 3, 1, 1);
    } else glass(&g);
    float c = (t - 0.55f) / 0.45f; /* content fades in once the panel is nearly there */
    Uint8 ca = (Uint8)(255 * (c < 0 ? 0 : c > 1 ? 1 : c));
    if (!ca) return;
    if (S.sheet.split) {
        draw_split(px, py, pw, ph, ca);
        return;
    }
    if (S.sheet.page == PAGE_FOLDER_VIEW) {
        folder_draw_grid(px, py, pw, ca);
        return;
    }
    draw_text(S.sheet.title, S.sheet.tw, S.sheet.th, px + (pw - S.sheet.tw) / 2, py + PAD, (Uint8)(TEXT_STATIC * ca / 255));
    float y = py + PAD + S.sheet.th + 24;
    for (int i = 0; i < S.sheet.nbody; i++) {
        draw_text(S.sheet.body[i], S.sheet.bw[i], S.sheet.bh[i], px + (pw - S.sheet.bw[i]) / 2, y, (Uint8)(TEXT_SECONDARY * ca / 255));
        y += S.sheet.bh[i] + 6;
    }
    if (S.sheet.nbody) y += 18;
    if (S.sheet_qr_s) { /* on white, like a printed code: phones read it at any brightness */
        float q = (float)S.sheet_qr_s, qx = px + (pw - q) / 2;
        r_shape(qx, y, q, q, 24, 255, 255, 255, ca, 0, 1, 1);
        if (S.sheet_qr) r_image(S.sheet_qr, qx + 18, y + 18, q - 36, q - 36, 255, 255, 255, ca, 0);
        y += q + 24;
    }
    if (S.sheet_big) {
        draw_text(S.sheet_big, S.sheet_big_w, S.sheet_big_h, px + (pw - S.sheet_big_w) / 2, y, ca);
        y += big;
    }
    if (S.sheet.code) { /* a code's boxes (origin.c) */
        draw_code(px, pw, y, ca);
        y += CODE_BOX_H + 24;
    }
    float bx = px + PAD, bw = pw - 2 * PAD, list_h = rows * (BH + BGAP);
    float more_above = fminf(fmaxf(S.sheet.scroll, 0), 1), more_below = fminf(fmaxf(nlist - rows - S.sheet.scroll, 0), 1);
    for (int i = 0; i < nlist; i++) {
        float ry = y + (i - S.sheet.scroll) * (BH + BGAP);
        /* rows sliding out of the list fade out; the rows at its edges dim while
         * more lie beyond them. Not the row in focus: with four rows or fewer on show the
         * list moves only once the focus is at its edge (main.c), and dimmed there its
         * white is grey and its words too pale to read */
        float out = fmaxf(y - ry, ry + BH - (y + list_h - BGAP));
        float k = 1 - fmaxf(out, 0) / (BH * 0.6f);
        if (k <= 0) continue;
        float top = fminf(fmaxf((ry - y) / (BH + BGAP), 0), 1), bottom = fminf(fmaxf((y + list_h - BGAP - ry - BH) / (BH + BGAP), 0), 1);
        if (i != S.sheet.index) {
            k *= 1 - 0.55f * more_above * (1 - top);
            k *= 1 - 0.55f * more_below * (1 - bottom);
        }
        draw_sheet_button(&S.sheet.it[i], i == S.sheet.index, bx, ry, bw, k, ca);
    }
    y += list_h;
    for (int i = nlist; i < S.sheet.n; i++, y += BH + BGAP) draw_sheet_button(&S.sheet.it[i], i == S.sheet.index, bx, y, bw, 1, ca);
}

void draw_ghost(void)
{
    if (!S.ghost.on) return;
    float t = S.ghost.t < 0 ? 0 : S.ghost.t;
    r_fill(0, 0, 0, (Uint8)(80 * t));
    float gx = S.ghost.fx + (S.ghost.px - S.ghost.fx) * t, gy = S.ghost.fy + (S.ghost.py - S.ghost.fy) * t;
    float gw = S.ghost.fw + (S.ghost.pw - S.ghost.fw) * t, gh = S.ghost.fh + (S.ghost.ph - S.ghost.fh) * t;
    float r0 = fminf(S.ghost.fw, S.ghost.fh) / 2, gr = r0 + (S.ghost.pr - r0) * t;
    if (gw < 1 || gh < 1) return;
    r_shadow(gx, gy, gw, gh, gr, 60, 24, 0.45f * t);
    Glass g = { gx, gy, gw, gh, gr, 1, t, -0.6f, -0.8f, 0, fminf(1, t * 1.5f), SHEET_TINT };
    glass(&g);
}
