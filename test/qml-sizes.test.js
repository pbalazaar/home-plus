/* The Control Center over other apps (native/qml) is drawn as Home+'s own (native/src), and
 * its sizes are copies of the launcher's: these keep the two in step. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const path = require('path');

const { settingsPages } = require('./settings-pages');

const ROOT = path.join(__dirname, '..');
const windows = process.platform === 'win32' && 'the service is built on Linux and macOS'; /* a reason to skip */
/* the launcher's own code: main.c, home.h and the files that include it (not the libraries: render.c, net.c, ...) */
const SRC = path.join(ROOT, 'native/src');
const C = fs.readdirSync(SRC).filter((f) => /\.[ch]$/.test(f)).sort()
  .map((f) => [f, fs.readFileSync(path.join(SRC, f), 'utf8')])
  .filter(([f, src]) => f === 'main.c' || f === 'home.h' || src.includes('#include "home.h"'))
  .map(([, src]) => src).join('\n');
const QML = fs.readFileSync(path.join(ROOT, 'native/qml/ControlCenterView.qml'), 'utf8');
const SETTINGS = fs.readFileSync(path.join(ROOT, 'native/qml/SettingsPanel.qml'), 'utf8');
const RECENTS = fs.readFileSync(path.join(ROOT, 'native/qml/RecentsStrip.qml'), 'utf8');
const PAGES = fs.readFileSync(path.join(ROOT, 'service/src/settings.c'), 'utf8');
/* the launcher's words as they show: its UTF-8 written out as bytes (\xE2\x80\x99) */
const WORDS = C.replace(/(?:\\x[0-9A-F]{2})+/g, (m) => Buffer.from(m.split('\\x').slice(1).map((h) => parseInt(h, 16))).toString('utf8'));

/* a #define's number, in the launcher */
function define(name) {
  const m = new RegExp(`^#define ${name} (\\d+)\\b`, 'm').exec(C);
  assert.ok(m, `the launcher defines ${name}`);
  return Number(m[1]);
}
/* a #define's colour, in the launcher: "255, 90, 80" */
function defineRgb(name) {
  const m = new RegExp(`^#define ${name} (\\d+), (\\d+), (\\d+)\\b`, 'm').exec(C);
  assert.ok(m, `the launcher defines ${name} as r, g, b`);
  return m.slice(1).map(Number);
}
/* a readonly int's value, in ControlCenterView.qml or another of them, worked out from the ones before it */
function prop(name, seen = {}, qml = QML) {
  const m = new RegExp(`readonly property int ${name}: ([^\\n/]+)`).exec(qml);
  assert.ok(m, `ControlCenterView.qml has ${name}`);
  const names = Object.keys(seen);
  return Function(...names, `return (${m[1]});`)(...names.map((n) => seen[n]));
}
/* a readonly colour, in ControlCenterView.qml, as r, g, b */
function color(name) {
  const m = new RegExp(`readonly property color ${name}: "#([0-9a-f]{6})"`, 'i').exec(QML);
  assert.ok(m, `ControlCenterView.qml has the colour ${name}`);
  return [0, 2, 4].map((i) => parseInt(m[1].slice(i, i + 2), 16));
}

test('qml sizes: the overlay\'s grid is where Home+\'s is, in the same units', () => {
  const seen = { large: 0 };
  for (const n of ['unit', 'gap', 'rightEdge', 'gridX', 'gridY', 'gridW']) seen[n] = prop(n, seen);
  assert.equal(seen.unit, define('CC_U'));
  assert.equal(seen.gap, define('CC_G'));
  assert.equal(seen.rightEdge, define('W') - define('DOCK_X'), 'RIGHT');
  assert.equal(seen.gridX, seen.rightEdge - 4 * define('CC_U') - 3 * define('CC_G'), 'cc_grid_x()');
  assert.match(C, /(?:static )?float cc_grid_y\(void\) \{ return TOP_Y \+ BAR \+ 26; \}/, 'cc_grid_y() as the overlay has it');
  const top = /#define TOP_Y \(S\.large_text \? (\d+) : (\d+)\)/.exec(C);
  const bar = /#define BAR \(S\.large_text \? (\d+) : (\d+)\)/.exec(C);
  assert.equal(seen.gridY, Number(top[2]) + Number(bar[2]) + 26, 'cc_grid_y()');
  assert.equal(prop('gridY', { large: 1 }), Number(top[1]) + Number(bar[1]) + 26, 'cc_grid_y() with large type');
  assert.equal(prop('gridRows'), define('CC_ROWS'), 'as many rows');
});

test('qml sizes: the overlay\'s gallery is Home+\'s', () => {
  for (const [q, c] of [['galW', 'GAL_W'], ['galPad', 'GAL_PAD'], ['galHead', 'GAL_HEAD'], ['galGroup', 'GAL_GROUP'], ['galGroupTop', 'GAL_GROUP_TOP'],
    ['galBtn', 'GAL_BTN'], ['galRow', 'GAL_ROW'], ['galNamePx', 'GAL_NAME_PX'], ['galNameGap', 'GAL_NAME_GAP']]) {
    assert.equal(prop(q), define(c), `${q} is ${c}`);
  }
});

test('qml sizes: the overlay\'s lists and sheets are Home+\'s', () => {
  for (const [q, c] of [['listRowH', 'CC_LIST_ROW_H'], ['listGap', 'CC_LIST_GAP'], ['listHead', 'CC_LIST_HEAD'], ['listPx', 'CC_LIST_PX'],
    ['detailPx', 'CC_DETAIL_PX'], ['sheetW', 'SHEET_W'], ['sheetPad', 'PAD'], ['sheetBtn', 'SHEET_BH'], ['sheetGap', 'SHEET_GAP'],
    ['sheetTitlePx', 'SHEET_TITLE_PX'], ['sheetBodyPx', 'SHEET_BODY_PX'], ['sheetButtonPx', 'SHEET_BUTTON_PX'], ['hintPx', 'HINT_PX'],
    ['hintAlpha', 'HINT_ALPHA'], ['textStatic', 'TEXT_STATIC'], ['textSecondary', 'TEXT_SECONDARY'], ['textTertiary', 'TEXT_TERTIARY']]) {
    assert.equal(prop(q), define(c), `${q} is ${c}`);
  }
  assert.match(C, /T\("Picture Mode"\) : people \? T\("Profiles"\) : T\("Inputs"\)/, 'Home+ calls its list Picture Mode');
  assert.match(QML, /"Picture Mode" : "Inputs"/, 'and so does the overlay');
});

test('qml sizes: the overlay\'s Settings is Home+\'s two panes', () => {
  for (const [q, c] of [['splitW', 'SPLIT_W'], ['splitH', 'SPLIT_H'], ['splitSide', 'SPLIT_SIDE'], ['splitCat', 'SPLIT_CAT'], ['splitCatGap', 'SPLIT_CAT_GAP'],
    ['splitRow', 'SPLIT_ROW'], ['splitGap', 'SPLIT_GAP'], ['splitTitlePx', 'SPLIT_TITLE_PX'], ['splitDescPx', 'SPLIT_DESC_PX'], ['splitHintPx', 'SPLIT_HINT_PX'],
    ['swatchD', 'SWATCH_D'], ['swatchPitch', 'SWATCH_PITCH']]) {
    assert.equal(prop(q, {}, SETTINGS), define(c), `${q} is ${c}`);
  }
  const catPx = prop('catPx', {}, SETTINGS);
  const large = { big: true, extra: false, catPx };
  const largePx = prop('sectionPx', large, SETTINGS);
  assert.ok(C.includes('text_render(S.f_medium, S.large_text ? ' + largePx + ' : ' + catPx + ', T(CATS[i].name)'), 'its list\'s words');
  for (const [q, c] of [['sideW', 'SIDE_W'], ['catH', 'CAT_H'], ['rowH', 'SET_ROW']]) {
    assert.ok(C.includes('#define ' + c + ' (S.large_text ? ' + prop(q, large, SETTINGS) + ' :'), c + ' matches the reflowed Settings panel');
  }
});

test('qml sizes: the pointer takes over as in Home+', () => {
  assert.equal(prop('ptrTakePx'), define('PTR_TAKE_PX'));
  assert.equal(prop('pressMs', { cc: {} }), define('LONG_PRESS_MS'));
  assert.equal(prop('pressMs', { cc: { holdMs: 1000 } }), 1000);
});

/* every page, with every row it can have (home: the Remote page's state, Home Chooser's say; language: /api/language's) */
const allPages = (home = {}, language = null) => settingsPages({
  prefs: { iconLook: 'tinted' }, layout: { hidden: ['a'] },
  home: Object.assign({ mode: 'watch', noFlashActive: false, noFlashAvailable: true, settingsKey: { available: true, on: true }, inputKey: { available: true, on: true }, piccap: true }, home),
  apps: [{ id: 'stremio', title: 'Stremio' }, { id: 'jellyfin', title: 'Jellyfin' }, { id: 'plex', title: 'Plex' }, { id: 'emby', title: 'Emby' },
    { id: 'youtube.leanback.v4', title: 'YouTube' }, { id: 'tv.stremioorigin.app', title: 'Stremio Origin' }],
  accounts: { stremio: {}, trakt: {}, jellyfin: {}, plex: {}, emby: {}, tmdb: {}, youtube: {}, stremioOrigin: {} }, language,
  wallpaper: true, wallpaperAlbum: true
}).pages;

/* Home+'s words: one of its texts as it is, or one whose %s holds a name from elsewhere ("Now: %s.") */
const FORMATS = [...WORDS.matchAll(/"([^"\n]*%s[^"\n]*)"/g)]
  .filter(([, f]) => f.replace(/%s/g, '').replace(/[^\p{L}]/gu, '').length >= 3) /* (not "%s", nor "%s · %s": they'd say anything) */
  .map(([, f]) => new RegExp(`^${f.split('%s').map((s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')).join('.+')}$`));
const says = (t) => WORDS.includes(`"${t}"`) || FORMATS.some((f) => f.test(t));

test('copy: Settings over other apps says what Home+ says', { skip: windows }, () => {
  let rows = 0;
  /* (and with Home Chooser installed, whose Remote page says other things; and with a language besides English, on Automatic
   * and picked: its own name is the language file's) */
  const languages = [{ tag: 'de', name: 'Deutsch', status: 'draft' }, { tag: 'en', name: 'English', status: 'checked' }];
  const pages = [].concat(allPages(), allPages({ mode: 'chooser', noFlashAvailable: false, settingsKey: { available: false, on: false } }),
    allPages({}, { language: 'en', choice: 'auto', languages }), allPages({}, { language: 'de', choice: 'de', languages }));
  for (const page of pages) {
    for (const t of [page.name, page.about]) assert.ok(says(t), `Home+ says "${t}"`);
    for (const line of (page.body || '').split('\n').filter((l) => l && !l.startsWith('Home+ 1.0.0,'))) assert.ok(WORDS.includes(line), `Home+ says "${line}"`);
    for (const r of page.rows) {
      rows++;
      assert.ok(says(r.label), `Home+ says "${r.label}"`);
      if (r.desc) assert.ok(says(r.desc), `Home+ says "${r.desc}"`);
      if (r.value && !/\d/.test(r.value) && !languages.some((l) => l.name === r.value)) assert.ok(says(r.value), `Home+ says "${r.value}"`);
    }
  }
  assert.ok(rows >= 25, `it found the rows: ${rows}`);
  for (const id of ['language', 'wallpaperEvery']) assert.ok(pages.some((p) => p.rows.some((r) => r.id === id)), `the row ${id} among them`);
});

test('copy: the keys\' hints and Recents\' words are Home+\'s', () => {
  for (const hint of [...SETTINGS.matchAll(/"([^"]*Back [^"]*)"/g)].map((m) => m[1]).filter((h) => !h.includes('Home+'))) {
    assert.ok(WORDS.includes(`"${hint}"`), `Home+ says "${hint}"`);
  }
  for (const words of ['OK opens  ·  Up closes', 'Close All', 'No apps running', 'Couldn’t load recent apps', 'Couldn’t close that app']) {
    assert.ok(RECENTS.includes(`"${words}"`), `the strip says "${words}"`);
    assert.ok(WORDS.includes(words), `Home+ says "${words}"`);
  }
});

test('qml sizes: Settings\' choices are the launcher\'s', () => {
  const list = (src, re) => re.exec(src)[1].split(',').map(Number);
  assert.deepEqual(list(PAGES, /DIM\[\] = \{ ([^}]+) \}/), list(C, /dim\[\] = \{ ([^}]+) \}/));
  assert.deepEqual(list(PAGES, /OFF\[\] = \{ ([^}]+) \}/), list(C, /off\[\] = \{ ([^}]+) \}/));
  assert.equal(Number(/#define DIM_DEFAULT (\d+)/.exec(PAGES)[1]), Number(/#define IDLE_DIM_MS \((\d+) \*/.exec(C)[1]));
  assert.equal(Number(/#define OFF_DEFAULT (\d+)/.exec(PAGES)[1]), Number(/#define IDLE_OFF_MS \((\d+) \*/.exec(C)[1]));
  const TINTS = /\} TINTS\[\] = [\s\S]*?;/.exec(C)[0];
  const tints = [...TINTS.matchAll(/\{ TN\("(\w+)"\), \{ (\d+), (\d+), (\d+) \} \}/g)].map((m) => [m[1], '#' + m.slice(2).map((n) => Number(n).toString(16).padStart(2, '0')).join('')]);
  assert.equal(tints.length, 10, 'Home+ has ten');
  for (const [name, hex] of tints) assert.match(PAGES, new RegExp(`\\{ tn\\("${name}"\\), +"${hex}" \\}`), `${name} is ${hex}`);
  const clients = [...C.matchAll(/\{ "([\w.]+)", SRC_(JELLYFIN|PLEX) \}/g)].map((m) => [m[1], m[2].toLowerCase()]);
  assert.equal(clients.length, 5, 'the other apps it knows');
  const known = [...PAGES.matchAll(/\{ "([\w.]+)", +"(\w+)" \}/g)].map((m) => `${m[1]} is ${m[2]}`);
  for (const [id, src] of clients) assert.ok(known.includes(`${id} is ${src}`), `${id} is ${src}`);
});

test('qml sizes: the editing hints say the same in both', () => {
  const hints = [...C.matchAll(/S\.cc\.(?:edit_hint|move_hint|no_room) = text_fit\(S\.f_medium, HINT_BIG, HINT_PX, T\("([^"]+)"\)/g)]
    .map((m) => m[1].replace(/\\xC2\\xB7/g, '·'));
  assert.equal(hints.length, 3, 'Home+ has three');
  for (const h of hints) assert.ok(QML.includes(`"${h}"`), `the overlay says "${h}"`);
});

/* Large Text (Settings -> Accessibility) grows the Control Center's words, Recents' and a toast's by a step for each
 * size: the launcher's steps (CC_BIG, HINT_BIG, LIST_BIG in home.h) are the overlay's, on the same sizes. */
test('qml sizes: Large Text grows the Control Center\'s and Recents\' words by the same steps in both', () => {
  const step = (name) => { /* from its line: #define NAME (<a size> + <the step> * S.large_text) */
    const line = C.split('\n').find((l) => l.startsWith(`#define ${name} (`)) || '';
    const m = / \+ (\d+) \* S\.large_text\)\s*$/.exec(line);
    assert.ok(m, `the launcher defines ${name} as a size and a step for each size of text`);
    return Number(m[1]);
  };
  const names = step('CC_BIG(px)'), hints = step('HINT_BIG'), rows = step('LIST_BIG(px)');
  const count = (text, part) => text.split(part).length - 1;
  /* what it is, the overlay's size, the launcher's call, and how many of the overlay's texts are that one (1 unless said) */
  const both = (qml, where, list) => {
    const sizes = {};
    for (const [what, size, call, n = 1] of list) {
      sizes[size] = (sizes[size] || 0) + n;
      assert.ok(C.includes(call), `${where}${what}: the launcher's grows too`);
    }
    /* every text of a size is counted, so one of the overlay's put back to a fixed size is missed */
    for (const size of Object.keys(sizes)) assert.equal(count(qml, `font.pixelSize: ${size}\n`), sizes[size], `${where}the overlay's texts at ${size}`);
  };
  both(QML, '', [
    ['a Large control\'s name', `24 + ${names} * view.large`, 'text_fit(S.f_semi, CC_BIG(24), 24, title,'],
    ['a control\'s name', `${define('CC_TITLE_PX')} + ${names} * view.large`, 'text_render(S.f_semi, CC_BIG(CC_TITLE_PX), title,'],
    ['a control\'s value (in its pill, and under a small one as it changes)', `18 + ${names} * view.large`, 'text_render(S.f_medium, CC_BIG(18), value,', 2],
    ['Reset', `24 + ${names} * view.large`, 'text_fit(S.f_semi, CC_BIG(24), 24, T("Reset"),'],
    ['a list\'s title', `24 + ${names} * view.large`, 'text_fit(S.f_semi, CC_BIG(24), 24, kind == 1 ?'],
    ['the gallery\'s title', `24 + ${names} * view.large`, 'text_fit(S.f_semi, CC_BIG(24), 24, T("Add a Control"),'],
    ['a list\'s rows', `view.listPx + ${rows} * view.large`, 'text_fit(S.f_medium, LIST_BIG(CC_LIST_PX), CC_LIST_PX, name,'],
    ['a row\'s tick or detail', `(parent.it.ticked ? view.listPx : view.detailPx) + ${rows} * view.large`, 'text_fit(S.f_medium, LIST_BIG(px), px, val,'],
    ['the editing hints, and what went wrong', `view.hintPx + ${hints} * view.large`, 'S.cc.problem = text_fit(S.f_medium, HINT_BIG, HINT_PX, text,', 2]
  ]);
  both(RECENTS, 'Recents, ', [
    ['a card\'s name', `24 + ${rows} * strip.view.large`, 'text_fit(S.f_semi, LIST_BIG(30), 30, jstr(v, "title"),'],
    ['what the keys do, and "No apps running"', `strip.view.hintPx + ${hints} * strip.view.large`, 'text_fit(S.f_medium, HINT_BIG, HINT_PX, T("OK opens']
  ]);
  assert.ok(C.includes('S.toast_tex = text_fit(S.f_medium, HINT_BIG, HINT_PX, text,'), 'a toast is a hint\'s size');
  /* On-screen tips off: no "OK opens · Up closes" under Recents' cards, in either */
  assert.ok(RECENTS.includes('!strip.view.cc.hideHints || !cards.count'), 'the overlay hides it');
  assert.match(C, /if \(!S\.hide_hints\) \{[^}]*T\("OK opens/, 'and so does the launcher');
});

/* The words the launcher writes for sheets, as C has them: each sheet_body() call's string literals, and the formats
 * of the snprintf()s into a buffer one is given (adjacent literals are one text, each side of a ?: its own; a format
 * may be looked up, T("...")). */
function sheetTexts(src) {
  const literal = '"(?:[^"\\\\\\n]|\\\\.)*"', texts = [], buffers = new Set();
  for (const m of src.matchAll(/\bsheet_body\(/g)) {
    let i = m.index + m[0].length, depth = 1; /* its argument: to the bracket that closes it, strings skipped */
    const start = i;
    for (; depth; i++) {
      if (src[i] === '"') { for (i++; src[i] !== '"'; i++) if (src[i] === '\\') i++; }
      else if (src[i] === '(') depth++;
      else if (src[i] === ')') depth--;
    }
    const arg = src.slice(start, i - 1);
    if (/^\w+$/.test(arg)) buffers.add(arg);
    texts.push(...[...arg.matchAll(new RegExp(`${literal}(?:\\s*${literal})*`, 'g'))].map((t) => t[0]));
  }
  for (const b of buffers) {
    for (const m of src.matchAll(new RegExp(`(?:snprintf|text_fmt)\\(${b}, sizeof ${b},\\s*(?:T\\()?((?:${literal}\\s*)+)`, 'g'))) texts.push(m[1].trim());
  }
  return texts;
}

/* (About had seven lines and showed five: two notices were never on screen) */
test('copy: a sheet\'s words are no more lines than it draws', () => {
  const max = define('SHEET_BODY_LINES'), texts = sheetTexts(C);
  assert.ok(texts.length >= 30, `it found them: ${texts.length}`);
  /* (About's is three lines put together, each a text of its own) */
  assert.ok(/text_fmt\(about, sizeof about, "%s\\n%s\\n%s", home, keys, T\("MIT licence/.test(C), 'About is three lines');
  assert.ok(texts.includes('"%s\\n%s\\n%s"'), 'About\'s among them');
  for (const t of texts) assert.ok(t.split('\\n').length <= max, `${t.split('\\n').length} lines, and a sheet draws ${max}: ${t}`);
});

/* what's on screen: the string literals of the launcher and the overlay that aren't JSON, paths or formats' innards */
function onScreen(src) {
  return [...src.matchAll(/"((?:[^"\\\n]|\\.)*)"/g)].map((m) => m[1]).filter((t) => /[A-Za-z]{2,} [A-Za-z]/.test(t) && !/[{}\/]|\\"/.test(t));
}

test('copy: apostrophes are curly, and no room is "No room"', () => {
  for (const [file, src] of [['the launcher', C], ['ControlCenterView.qml', QML], ['SettingsPanel.qml', SETTINGS], ['RecentsStrip.qml', RECENTS], ['settings.c', PAGES]]) {
    const straight = onScreen(src).filter((t) => /[A-Za-z]'[a-z]/.test(t));
    assert.deepEqual(straight, [], `${file}: straight apostrophes`);
    assert.doesNotMatch(src, /No Room/, `${file}: "No room", as the hints are in sentence case`);
  }
});

test('qml sizes: one red for what can\'t be undone, on glass and on white, in both', () => {
  assert.deepEqual(color('red'), defineRgb('RED_ON_GLASS'));
  assert.deepEqual(color('redOnWhite'), defineRgb('RED_ON_WHITE'));
  const reds = QML.match(/"#[0-9a-f]{6}"/gi).map((h) => h.slice(2, 8).toLowerCase()).filter((h) => {
    const [r, g, b] = [0, 2, 4].map((i) => parseInt(h.slice(i, i + 2), 16));
    return r > 180 && g < 120 && b < 120;
  });
  assert.deepEqual([...new Set(reds)].sort(), ['d72828', 'ff5a50'], 'no other red in the overlay');
});

test('qml hygiene: pointer hover uses pointerMoved() everywhere in the overlay', () => {
  for (const [file, src] of [['ControlCenterView.qml', QML], ['SettingsPanel.qml', SETTINGS], ['RecentsStrip.qml', RECENTS]]) {
    assert.doesNotMatch(src, /\bonEntered\s*:/, `${file}: use onPositionChanged + pointerMoved() so resting pointer cannot steal focus`);
  }
});
