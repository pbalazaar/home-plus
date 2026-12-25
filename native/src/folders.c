/* Folders share the app grid's order and the launcher's regular app launch path. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "home.h"

enum { MINI_COLS = 3, MINI_COUNT = 6, OPEN_COLS = 4, OPEN_ROWS = 3,
       CARD_W = 226, CARD_H = 136, CARD_GAP = 32, ROW_PITCH = 192 };

int folder_value(int slot) { return -2 - slot; }

Folder *folder_at(int item)
{
    if (item < 0 || item >= S.nitems || S.items[item] >= ITEM_HIDDEN) return NULL;
    int slot = -2 - S.items[item];
    return slot < MAX_FOLDERS && S.folders[slot].id[0] ? &S.folders[slot] : NULL;
}

static void folder_clear(Folder *folder)
{
    tex_free(&folder->label);
    tex_free(&folder->headline);
    memset(folder, 0, sizeof *folder);
}

void folder_parse(const cJSON *layout)
{
    for (int i = 0; i < MAX_FOLDERS; i++) folder_clear(&S.folders[i]);
    cJSON *entry;
    int slot = 0;
    cJSON_ArrayForEach(entry, cJSON_GetObjectItem(layout, "folders")) {
        const char *id = jstr(entry, "id"), *title = jstr(entry, "title");
        if (strncmp(id, "folder:", 7) || strlen(id) >= ID_LEN || !title[0]) continue;
        Folder *f = &S.folders[slot];
        cJSON *id_json;
        cJSON_ArrayForEach(id_json, cJSON_GetObjectItem(entry, "apps")) {
            if (!cJSON_IsString(id_json) || !id_json->valuestring[0] || strlen(id_json->valuestring) >= ID_LEN) continue;
            copy_id(f->members[f->count++], id_json->valuestring);
            if (f->count == FOLDER_APPS) break;
        }
        if (!f->count) continue;
        copy_id(f->id, id);
        text_fmt(f->title, sizeof f->title, "%s", title);
        if (++slot == MAX_FOLDERS) break;
    }
}

void folder_write(cJSON *layout)
{
    cJSON *arr = cJSON_AddArrayToObject(layout, "folders");
    for (int i = 0; i < MAX_FOLDERS; i++) {
        const Folder *f = &S.folders[i];
        if (!f->id[0]) continue;
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddItemToArray(arr, entry);
        cJSON_AddStringToObject(entry, "id", f->id);
        cJSON_AddStringToObject(entry, "title", f->title);
        cJSON *members = cJSON_AddArrayToObject(entry, "apps");
        for (int m = 0; m < f->count; m++) cJSON_AddItemToArray(members, cJSON_CreateString(f->members[m]));
    }
}

void folder_cache(void)
{
    memset(S.folder_for_app, 0, sizeof S.folder_for_app);
    for (int i = 0; i < MAX_FOLDERS; i++) {
        Folder *f = &S.folders[i];
        f->nvisible = 0;
        for (int m = 0; m < f->count; m++) {
            App *a = app_by_id(f->members[m]);
            if (!a || a->deleted || is_hidden(a->id)) continue;
            int app = (int)(a - S.apps);
            if (S.folder_for_app[app]) continue;
            S.folder_for_app[app] = i + 1;
            if (!in_row(a)) f->visible[f->nvisible++] = app;
        }
    }
}

static int item_for(int value)
{
    for (int i = 0; i < S.nitems; i++) if (S.items[i] == value) return i;
    return -1;
}

static Folder *folder_by_id(const char *id)
{
    for (int i = 0; i < MAX_FOLDERS; i++)
        if (S.folders[i].id[0] && !strcmp(S.folders[i].id, id)) return &S.folders[i];
    return NULL;
}

static Folder *free_folder(void)
{
    for (int i = 0; i < MAX_FOLDERS; i++) if (!S.folders[i].id[0]) return &S.folders[i];
    return NULL;
}

static int loose_apps(void)
{
    int count = 0;
    for (int i = 0; i < S.nitems; i++) count += S.items[i] >= 0;
    return count;
}

int folder_can_create(void) { return free_folder() && loose_apps() > 1; }

void folder_options(Folder *folder)
{
    sheet_open(folder->title);
    sheet_add(T("Move"), ACT_MOVE, 0, 0);
    sheet_add(T("Move to Front"), ACT_FRONT, 0, 0);
    if (folder->count < FOLDER_APPS && loose_apps()) sheet_add(T("Add App"), ACT_FOLDER_PICK, FOLDER_ADD, 0);
    sheet_add(T("Move App Out"), ACT_FOLDER_PICK, FOLDER_REMOVE, 0);
    sheet_add(T("Ungroup Apps"), ACT_FOLDER_UNGROUP, 0, 0);
    sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
}

void folder_picker(int mode)
{
    Folder *f = folder_at(S.focus);
    App *seed = item_app(S.focus);
    if (mode == FOLDER_CREATE ? !seed : !f) return;
    copy_id(S.folder_edit, mode == FOLDER_CREATE ? seed->id : f->id);
    sheet_open(mode == FOLDER_CREATE ? T("Choose an App to Group With") :
               mode == FOLDER_ADD ? T("Add App to Folder") : T("Move App Out"));
    if (mode == FOLDER_REMOVE) {
        for (int i = 0; i < f->nvisible; i++) {
            const App *a = &S.apps[f->visible[i]];
            sheet_add_app(a->title, ACT_FOLDER_MEMBER, a->id, 0);
            S.sheet.it[S.sheet.n - 1].arg = mode;
        }
    } else {
        for (int i = 0; i < S.nitems && S.sheet.n < MAX_SHEET - 1; i++) {
            App *a = item_app(i);
            if (!a || (mode == FOLDER_CREATE && a == seed)) continue;
            sheet_add_app(a->title, ACT_FOLDER_MEMBER, a->id, 0);
            S.sheet.it[S.sheet.n - 1].arg = mode;
        }
    }
    sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
}

static void replace_tile(int at, const int *tiles, int count)
{
    memmove(S.items + at + count, S.items + at + 1, (S.nitems - at - 1) * sizeof S.items[0]);
    if (count) memcpy(S.items + at, tiles, count * sizeof S.items[0]);
    S.nitems += count - 1;
}

static void folder_commit(int focus)
{
    S.focus = focus;
    save_layout();
    rebuild_items();
    S.shelf_cur = S.page_app = S.prev_app = -1;
}

void folder_member(int mode, const char *id)
{
    App *app = app_by_id(id);
    if (!app || app->deleted || is_hidden(id)) return;
    int index = (int)(app - S.apps), loose = item_for(index);
    if (mode == FOLDER_CREATE) {
        App *seed = app_by_id(S.folder_edit);
        Folder *f = free_folder();
        int at = seed ? item_for((int)(seed - S.apps)) : -1;
        if (!f || at < 0 || loose < 0 || at == loose) return;
        char folder_id[32];
        int serial = 0;
        do {
            snprintf(folder_id, sizeof folder_id, "folder:%d", ++serial);
        } while (folder_by_id(folder_id));
        copy_id(f->id, folder_id);
        text_fmt(f->title, sizeof f->title, T("%s Folder"), seed->title);
        copy_id(f->members[f->count++], seed->id);
        copy_id(f->members[f->count++], id);
        S.items[at] = folder_value((int)(f - S.folders));
        replace_tile(loose, NULL, 0);
        folder_commit(at - (loose < at));
        return;
    }
    Folder *f = folder_by_id(S.folder_edit);
    if (!f) return;
    int tile = folder_value((int)(f - S.folders)), at = item_for(tile);
    if (at < 0) return;
    if (mode == FOLDER_ADD && loose >= 0 && f->count < FOLDER_APPS) {
        copy_id(f->members[f->count++], id);
        replace_tile(loose, NULL, 0);
        folder_commit(at - (loose < at));
    } else if (mode == FOLDER_REMOVE) {
        for (int i = 0; i < f->count; i++) {
            if (strcmp(f->members[i], id)) continue;
            if (i + 1 < f->count)
                memmove(f->members[i], f->members[i + 1], (f->count - i - 1) * sizeof f->members[0]);
            f->count--;
            int remaining = f->nvisible > 1;
            int tiles[] = { tile, index };
            if (!f->count) folder_clear(f);
            replace_tile(at, remaining ? tiles : &index, remaining ? 2 : 1);
            folder_commit(at + remaining);
            return;
        }
    }
}

void folder_ungroup(void)
{
    Folder *f = folder_at(S.focus);
    if (!f) return;
    replace_tile(S.focus, f->visible, f->nvisible);
    folder_clear(f);
    folder_commit(S.focus);
}

void folder_open(Folder *f)
{
    if (!f || !f->nvisible) return;
    sheet_open(f->title);
    for (int i = 0; i < f->nvisible; i++) {
        const App *a = &S.apps[f->visible[i]];
        sheet_add_w(a->title, ACT_FOLDER_LAUNCH, 0, 0, CARD_W + 12);
        copy_id(S.sheet.it[S.sheet.n - 1].id, a->id);
    }
    S.sheet.page = PAGE_FOLDER_VIEW;
}

void folder_launch(const char *id)
{
    App *a = app_by_id(id);
    if (!a || a->deleted || is_hidden(id)) return;
    char msg[ID_LEN + 32];
    text_fmt(msg, sizeof msg, T("Opening %s\xE2\x80\xA6"), a->title);
    toast(msg, 3000);
    launch(id, NULL);
}

int folder_key(SDL_Keycode key)
{
    if (S.sheet.page != PAGE_FOLDER_VIEW) return 0;
    int i = S.sheet.index, col = i % OPEN_COLS;
    switch (key) {
    case SDLK_LEFT: if (col) i--; break;
    case SDLK_RIGHT: if (col < OPEN_COLS - 1 && i + 1 < S.sheet.n) i++; break;
    case SDLK_UP: if (i >= OPEN_COLS) i -= OPEN_COLS; break;
    case SDLK_DOWN:
        if (i / OPEN_COLS < (S.sheet.n - 1) / OPEN_COLS)
            i = i + OPEN_COLS < S.sheet.n ? i + OPEN_COLS : S.sheet.n - 1;
        break;
    default: return 0;
    }
    S.sheet.index = i;
    return 1;
}

static int open_columns(void) { return S.sheet.n < OPEN_COLS ? S.sheet.n : OPEN_COLS; }

static int open_first(void)
{
    int row = S.sheet.index / OPEN_COLS;
    return row < OPEN_ROWS ? 0 : (row - OPEN_ROWS + 1) * OPEN_COLS;
}

void folder_grid_size(float *w, float *h)
{
    int cols = open_columns(), rows = (S.sheet.n + OPEN_COLS - 1) / OPEN_COLS;
    if (rows > OPEN_ROWS) rows = OPEN_ROWS;
    *w = 2 * PAD + cols * (CARD_W + CARD_GAP) - CARD_GAP;
    if (*w < SHEET_W) *w = SHEET_W;
    if (S.sheet.tw + 2 * PAD > *w) *w = S.sheet.tw + 2 * PAD;
    *h = 2 * PAD + rows * ROW_PITCH - 12;
}

static void card_at(float px, float py, float w, int cell, float *x, float *y)
{
    float width = open_columns() * (CARD_W + CARD_GAP) - CARD_GAP;
    *x = px + (w - width) / 2 + (cell % OPEN_COLS) * (CARD_W + CARD_GAP);
    *y = py + PAD + (cell / OPEN_COLS) * ROW_PITCH;
}

int folder_hit(int mx, int my, int apply)
{
    if (S.sheet.page != PAGE_FOLDER_VIEW) return -1;
    int first = open_first();
    for (int i = first; i < S.sheet.n && i < first + OPEN_ROWS * OPEN_COLS; i++) {
        float x, y;
        card_at(S.sheet.px, S.sheet.py, S.sheet.pw, i - first, &x, &y);
        if (mx < x || mx >= x + CARD_W || my < y || my >= y + CARD_H + 40) continue;
        if (apply) S.sheet.index = i;
        return 1;
    }
    return 0;
}

void folder_draw_grid(float px, float py, float w, Uint8 alpha)
{
    float pill_w = S.sheet.tw + 56, pill_h = S.sheet.th + 24;
    float pill_x = px + (w - pill_w) / 2, pill_y = py - pill_h - 18;
    if (S.high_contrast) {
        r_shape(pill_x, pill_y, pill_w, pill_h, pill_h / 2, 8, 11, 16, alpha, 0, 1, 1);
        r_shape(pill_x, pill_y, pill_w, pill_h, pill_h / 2, 255, 255, 255, alpha, 2, 1, 1);
    } else panel(0, pill_x, pill_y, pill_w, pill_h, pill_h / 2, 1, 0, alpha / 255.0f);
    draw_text(S.sheet.title, S.sheet.tw, S.sheet.th, pill_x + 28, pill_y + 12, alpha);
    int first = open_first();
    for (int i = first; i < S.sheet.n && i < first + OPEN_ROWS * OPEN_COLS; i++) {
        const SheetItem *it = &S.sheet.it[i];
        App *a = app_by_id(it->id);
        if (!a || a->deleted || is_hidden(it->id)) continue;
        float x, y;
        card_at(px, py, w, i - first, &x, &y);
        int focused = i == S.sheet.index;
        float grow = focused ? 8 : 0;
        draw_big_tile(a, x - grow, y - grow, CARD_W + 2 * grow, CARD_H + 2 * grow, 23, alpha, focused, 0, 1);
        if (focused) {
            r_shape(x - grow, y - grow, CARD_W + 2 * grow, CARD_H + 2 * grow, 23,
                    255, 255, 255, alpha, S.strong_focus ? 5 : 2, 1, 1);
            draw_text(it->tex, it->w, it->h, x + (CARD_W - it->w) / 2, y + CARD_H + 16, alpha);
        }
    }
    int rows = (S.sheet.n + OPEN_COLS - 1) / OPEN_COLS;
    if (rows > OPEN_ROWS) {
        float track = OPEN_ROWS * ROW_PITCH - 20, thumb = track * OPEN_ROWS / rows;
        float y = py + PAD + track * (first / OPEN_COLS) / rows;
        r_shape(px + w - PAD / 2, y, 4, thumb, 2, 255, 255, 255, (Uint8)(alpha * 0.6f), 0, 1, 1);
    }
}

void folder_draw_minis(const Folder *folder, float x, float y, float w, float h, Uint8 alpha, int backdrop)
{
    float gap = w * 0.043f, pad = w * 0.115f;
    float mw = (w - pad * 2 - gap * (MINI_COLS - 1)) / MINI_COLS, mh = mw * TILE_H / TILE_W;
    for (int i = 0; i < folder->nvisible && i < MINI_COUNT; i++) {
        float bx = x + pad + (i % MINI_COLS) * (mw + gap);
        float by = y + h * 0.105f + (i / MINI_COLS) * (mh + gap);
        draw_big_tile(&S.apps[folder->visible[i]], bx, by, mw, mh, mh * 0.19f, alpha, 0, backdrop, 1);
    }
}

void folder_draw_label(Folder *folder, float cx, float y, Uint8 alpha)
{
    if (!folder->label)
        folder->label = text_render(S.f_medium, S.large_text ? 32 + 5 * S.large_text : 26,
                                    folder->title, GRID_W + 16, &folder->lw, &folder->lh);
    draw_text(folder->label, folder->lw, folder->lh, cx - folder->lw / 2.0f, y - folder->lh / 2.0f, alpha);
}

void folder_draw_shelf(Folder *folder, float dy, Uint8 alpha, int backdrop)
{
    const float w = 470, h = w * TILE_H / TILE_W, x = RIGHT - w, y = SAFE_Y + 136, radius = 44;
    Uint8 tile_alpha = (Uint8)(alpha * (1 - smooth01(0, 0.5f, S.cc.t)));
    if (tile_alpha) {
        panel(backdrop, x, y, w, h, radius, 1, 0, tile_alpha / 255.0f);
        r_shape(x, y, w, h, radius, 255, 255, 255, (Uint8)(tile_alpha * 0.15f), 2, 1, 1);
        folder_draw_minis(folder, x, y, w, h, tile_alpha, backdrop);
    }
    if (!folder->headline)
        folder->headline = text_render(S.f_bold, S.large_text ? 68 + 8 * S.large_text : 62, folder->title,
                                       RAIL_TEXT_MAX_W, &folder->hw, &folder->hh);
    draw_text(folder->headline, folder->hw, folder->hh, LEFT, 340 + dy, alpha);
    if (S.hide_hints || S.moving) return;
    Tex *hint = S.sub_tex;
    int sw = S.sw, sh = S.sh;
    if (S.zone == ZONE_TOP) hint = S.top_hint[S.top_index], sw = S.top_hw[S.top_index], sh = S.top_hh[S.top_index];
    draw_text(hint, sw, sh, LEFT, 350 + folder->hh + dy, (Uint8)(alpha * HINT_OPACITY * (1 - fminf(S.cc.t, 1))));
}
