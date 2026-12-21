/* tools/locales.mjs: the texts Home+ looks up, the check of a language's file, and the made-up language. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const url = require('url');
const { spawnSync } = require('child_process');

const ROOT = path.join(__dirname, '..');
const TOOL = path.join(ROOT, 'tools', 'locales.mjs');
const module_ = (file) => import(url.pathToFileURL(file).href); /* (as an address: Windows' loader takes no bare path, "D:" would be its scheme) */
const tool = () => module_(TOOL);
let lang; /* what a language's file and its placeholders are, to the tool */
test.before(async () => { lang = await module_(path.join(ROOT, 'tools', 'locale-lib.mjs')); });

function language(t, name, data) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-locales-'));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const file = path.join(dir, name);
  fs.writeFileSync(file, typeof data === 'string' ? data : JSON.stringify(data));
  return file;
}

const TEXTS = new Map(['Home Button', 'Sign Out of %s?', 'Season %d  ·  Episode %d', 'Two lines\nof words', 'Off'].map((t) => [t, {}]));

test('locales: C string literals, as the compiler reads them', async () => {
  const { cStrings } = await tool();
  const found = cStrings([
    '#include "home.h"',
    '/* "not this" */ // "nor this"',
    'static const char *const NAMES[] = { TN("Red"), "plain" };',
    'void f(void) {',
    '    char c = \'"\';',
    '    toast(T("Couldn\\xE2\\x80\\x99t open it\\n"',
    '            "at all"), 3000);',
    '    row(T("Label"), on ? T("On") : T("Off"), ACT, 0, 1, "its \\"description\\"");',
    '    snprintf(buf, sizeof buf, "%s \\xC2\\xB7 %d\\101", name, 3);',
    '}'
  ].join('\n'));
  assert.deepEqual(found.map((s) => s.text), ['Red', 'plain', 'Couldn’t open it\nat all', 'Label', 'On', 'Off', 'its "description"', '%s · %dA']);
  const by = (text) => found.find((s) => s.text === text);
  assert.deepEqual(by('Red').stack.map((f) => f.name), ['{', 'TN'], 'a table\'s entry, marked');
  assert.deepEqual(by('plain').stack, [{ name: '{', arg: 1 }], 'and one that isn\'t');
  assert.equal(by('Couldn’t open it\nat all').line, 6, 'two literals side by side are one text, at the first one\'s line');
  assert.deepEqual(by('Off').stack, [{ name: '{', arg: 0 }, { name: 'row', arg: 1 }, { name: 'T', arg: 0 }], 'which call, and which argument of it');
  assert.deepEqual(by('its "description"').stack.pop(), { name: 'row', arg: 5 });
  const source = 'x = T("a" "b");';
  assert.equal(source.slice(cStrings(source)[0].start, cStrings(source)[0].end), '"a" "b"', 'where it starts and ends');
});

test('locales: every text Home+ looks up is found, and none goes to the screen without a lookup', async () => {
  const { collect } = await tool();
  const { texts, problems } = collect();
  assert.deepEqual(problems, []);
  const launcher = [...texts].filter(([, t]) => t.parts.includes('launcher')).map(([text]) => text);
  assert.ok(launcher.length > 300, `the launcher's: ${launcher.length}`);
  for (const text of ['Check for Updates', 'Sign Out of %s?', '%d min left', 'Couldn’t delete it: %s', 'OK or → opens  ·  Back closes Settings',
    'Remote & Startup', 'Choose what your buttons open and how your TV starts.', 'Text & Display', 'Easy to Read', 'Indigo', 'Tinted', 'Large', '“%s” is in %s’s Continue Watching',
    'Scan this with your phone, or go to %s\nand enter the code below.', 'Setting Up Home+']) {
    assert.ok(texts.has(text), `"${text}"`);
  }
  for (const name of ['Home+', 'Stremio', 'Jellyfin', 'Plex', 'Emby', 'YouTube', 'TMDB']) assert.ok(!texts.has(name), `${name} is a name, the same in every language`);
  for (const [text] of texts) assert.ok(lang.specs(text), `"${text}" could have a translation`);
  assert.match(texts.get('Cancel').where[0], /^native\/src\/\w+\.c:\d+$/, 'and where each is');
});

test('locales: the tool takes a translation when the launcher and the service would', () => {
  for (const c of JSON.parse(fs.readFileSync(path.join(__dirname, 'fixtures', 'placeholders.json'), 'utf8'))) {
    assert.equal(lang.sameFormat(c.english, c.translation), c.ok, `"${c.english}" / "${c.translation}": ${c.why}`);
  }
});

test('locales: a language\'s file that Home+ can use', async (t) => {
  const { checkLanguage } = await tool();
  const file = language(t, 'de.json', { name: 'Deutsch', status: 'draft', strings: {
    'Home Button': 'Home-Taste', 'Sign Out of %s?': 'Von %s abmelden?', 'Season %d  ·  Episode %d': 'Folge %2$d  ·  Staffel %1$d',
    'Two lines\nof words': 'Zwei Zeilen\nmit Worten', Off: 'Aus'
  } });
  assert.deepEqual(checkLanguage(file, TEXTS), { problems: [], notes: [] });
});

test('locales: what\'s wrong with a language\'s file, and what\'s only worth knowing', async (t) => {
  const { checkLanguage } = await tool();
  const check = (name, data) => checkLanguage(language(t, name, data), TEXTS);
  const one = (strings) => check('de.json', { name: 'Deutsch', status: 'draft', strings: Object.assign({
    'Home Button': 'a', 'Sign Out of %s?': '%s', 'Season %d  ·  Episode %d': '%d %d', 'Two lines\nof words': 'b', Off: 'c' }, strings) });
  assert.match(one({ 'Sign Out of %s?': 'Abmelden?' }).problems[0], /"Sign Out of %s\?"/, 'a placeholder gone');
  assert.match(one({ 'Sign Out of %s?': 'Von %d abmelden?' }).problems[0], /"Sign Out of %s\?"/, 'or of another kind');
  assert.match(one({ 'Season %d  ·  Episode %d': 'Folge %2$d von %2$d' }).problems[0], /Season/, 'a number that names none, or one left out');
  assert.match(one({ 'Home Button': '100% Home' }).problems[0], /"Home Button"/, 'a % that isn\'t a placeholder');
  assert.match(one({ 'Home Button': 'Home\nTaste' }).problems[0], /more lines/, 'more lines than the English');
  assert.deepEqual(one({ 'Two lines\nof words': 'Eine Zeile' }).problems, [], '(fewer is fine)');
  assert.match(one({ Off: 'Aus %%' }).problems[0], /%%/, 'a doubled percent sign where nothing is filled in');
  assert.match(one({ Off: 'x'.repeat(2001) }).problems[0], /"Off"/, 'too long to take');
  assert.match(check('de.json', { name: 'Deutsch', status: 'done', strings: {} }).problems[0], /"status"/);
  assert.match(check('de.json', { name: '', status: 'draft', strings: {} }).problems[0], /"name"/);
  assert.match(check('de.json', '{ not json').problems[0], /^de\.json: /, 'a file that isn\'t JSON');
  assert.match(check('Deutsch!.json', { name: 'Deutsch', status: 'draft', strings: {} }).problems[0], /^Deutsch!\.json: /, 'a name that isn\'t a language\'s tag');
  const partly = check('de.json', { name: 'Deutsch', status: 'draft', strings: { Off: 'Aus', 'Long Gone': 'Lange weg' } });
  assert.deepEqual(partly.problems, [], 'texts without a translation, and translations without a text, are no fault');
  assert.equal(partly.notes.length, 2);
  assert.match(partly.notes[0], /1 for texts Home\+ no longer has: "Long Gone"/);
  assert.match(partly.notes[1], /4 of 5 texts have no translation/);
});

test('locales: the made-up language keeps what a text is filled with', async () => {
  const { pseudoText, pseudo, collect } = await tool();
  assert.equal(pseudoText('Off'), '[Óff]', 'short ones only get brackets and accents');
  assert.equal(pseudoText('Sign Out of %s?'), '[Sígñ Óút óf %s? éééé]', 'longer ones a third more (13 characters, and 5)');
  assert.equal(pseudoText('Two lines\nof words').split('\n').length, 2, 'as many lines');
  assert.equal(pseudoText('%d:%02d'), '%d:%02d', 'nothing to read, nothing changed');
  assert.equal(pseudoText('›'), '›');
  const made = pseudo(collect().texts);
  assert.equal(made.status, 'draft');
  const strings = Object.keys(made.strings);
  assert.ok(strings.length > 300);
  for (const english of strings) {
    assert.ok(lang.sameFormat(english, made.strings[english]), `Home+ would take "${made.strings[english]}"`);
    assert.equal(made.strings[english].split('\n').length, english.split('\n').length);
  }
});

const DRAWN = new Map(['Off', 'Settings', 'Home Button', 'Open %s', 'Open Home+ at Startup', 'Sign Out of %s?', 'Season %d  ·  Episode %d',
  'Home+ %s, set up', 'Go to %s\nand enter the code', 'Two lines\nof words', 'of words', '%s · %d'].map((t) => [t, {}]));

test('locales: which of Home+\'s texts a drawn line is', async () => {
  const { matcher } = await tool();
  const find = matcher(DRAWN);
  assert.deepEqual(find('Off'), { english: 'Off', line: 0, first: 0, args: [] });
  assert.deepEqual(find('Open Netflix'), { english: 'Open %s', line: 0, first: 0, args: ['Netflix'] }, 'a format, with what filled it');
  assert.equal(find('Open Home+ at Startup').english, 'Open Home+ at Startup', 'a text of its own isn\'t another\'s format filled in');
  assert.deepEqual(find('Season 2  ·  Episode 10').args, ['2', '10']);
  assert.equal(find('Season two  ·  Episode 10'), null, 'a number\'s place takes a number');
  assert.deepEqual(find('Go to plex.tv/link'), { english: 'Go to %s\nand enter the code', line: 0, first: 0, args: ['plex.tv/link'] }, 'a sheet draws a text line by line');
  assert.deepEqual(find('and enter the code'), { english: 'Go to %s\nand enter the code', line: 1, first: 1, args: [] }, 'the second line: one placeholder comes before it');
  assert.equal(find('Two lines').english, 'Two lines\nof words');
  assert.deepEqual(find('of words'), { english: 'of words', line: 0, first: 0, args: [] }, 'a text of its own before the same words as another\'s line');
  assert.equal(find('Netflix'), null, 'an app\'s name is nobody\'s text');
  assert.equal(find('Glass City · 4'), null, 'a format that says nothing can\'t be told from anything');
});

test('locales: the places file keeps Home+\'s texts where they were drawn, and refuses a cut one', async () => {
  const { places, placeLines } = await tool();
  const notes = [
    'Inter-Medium.ttf\t31\t600\t0\tSign Out of Jellyfin?',
    'Inter-Medium.ttf\t31\t600\t0\tHome Button',
    'Inter-Medium.ttf\t31\t600\t0\tHome Button', /* drawn again */
    'Inter-Medium.ttf\t24.5\t760\t0\tHome Button',
    'Inter-Bold.ttf\t66\t864\t1\tSevered Signals: The Long Orbit', /* a title, cut: not Home+\'s */
    'Inter-Medium.ttf\t26\t900\t0\tHome+ 1.2.3, set up',
    'Inter-Medium.ttf\t26\t900\t0\tand enter the code',
    ''
  ].join('\n');
  const made = places(notes, DRAWN, '1.2.3');
  assert.deepEqual(made.cut, []);
  assert.deepEqual(made.lines, [
    'Inter-Medium.ttf\t24.5\t760\tHome Button',
    'Inter-Medium.ttf\t31\t600\tHome Button',
    'Inter-Medium.ttf\t26\t900\tHome+ 0.0.0, set up', /* (a release doesn't change the file) */
    'Inter-Medium.ttf\t31\t600\tSign Out of Jellyfin?',
    'Inter-Medium.ttf\t26\t900\tand enter the code'
  ], 'each once, by its words');
  assert.deepEqual(placeLines(`# about the file\n${made.lines.join('\n')}\n`)[0], { font: 'Inter-Medium.ttf', size: 24.5, limit: 760, lines: 0, cut: false, words: 'Home Button' });
  const wrapped = places([
    'Inter-Medium.ttf\t26\t900x8\t0\tGo to plex.tv/link\\nand enter the code',
    'Inter-Medium.ttf\t26\t900x8\t0\tHome+ 1.2.3, set up\\nOff',
    ''
  ].join('\n'), DRAWN, '1.2.3');
  assert.deepEqual(wrapped.cut, []);
  assert.deepEqual(wrapped.lines, [
    'Inter-Medium.ttf\t26\t900x8\tGo to plex.tv/link\\nand enter the code',
    'Inter-Medium.ttf\t26\t900x7\tHome+ 0.0.0, set up',
    'Inter-Medium.ttf\t26\t900x7\tOff'
  ], 'wrapped blocks stay whole when matched, or split by paragraph when joined from separate texts');
  assert.deepEqual(placeLines(wrapped.lines[0])[0], { font: 'Inter-Medium.ttf', size: 26, limit: 900, lines: 8, cut: false, words: 'Go to plex.tv/link\nand enter the code' });
  const cutWrap = places('Inter-Medium.ttf\t26\t900x2\t1\tTwo lines\\nof words\n', DRAWN, '1.2.3');
  assert.match(cutWrap.cut[0], /doesn't fit in 2 lines of 900 px/);
  const cut = places('Inter-Medium.ttf\t31\t380\t1\tOpen Home+ at Startup\nInter-Medium.ttf\t31\t380\t0\tOff\n', DRAWN, '1.2.3');
  assert.equal(cut.cut.length, 1);
  assert.match(cut.cut[0], /"Open Home\+ at Startup" is cut where it's drawn: Inter-Medium\.ttf at 31 px has 380 px there/);
});

test('locales: a translation is measured where its English is drawn', async () => {
  const { checkWidths, stalePlaces, unplaced } = await tool();
  const measure = (lines) => lines.map((l) => (l.words ? [...l.words].length * 10 + 4 : 0)); /* 10 px a character, and the margin */
  const where = [
    'Inter-Medium.ttf\t31\t120\tHome Button',
    'Inter-Medium.ttf\t31\t250\tSign Out of Jellyfin?',
    'Inter-Medium.ttf\t31\t150\tOpen Settings',
    'Inter-Medium.ttf\t26\t260\tSeason 2  ·  Episode 10',
    'Inter-Medium.ttf\t26\t300\tGo to plex.tv/link',
    'Inter-Medium.ttf\t26\t300\tand enter the code',
    'Inter-Medium.ttf\t26\t50\tOff',
    'Inter-Medium.ttf\t26\t900\tA Text Home+ Had Once'
  ].join('\n');
  const check = (strings) => checkWidths(where, DRAWN, { tag: 'xx', strings }, measure).problems;
  assert.deepEqual(check({}), [], 'nothing translated: as the English is, which fit when it was drawn');
  assert.deepEqual(check({ 'Home Button': 'Home-Taste', 'Sign Out of %s?': 'Von %s abmelden?', Off: 'Aus' }), [], 'these fit');
  assert.deepEqual(check({ 'Home Button': 'Startbildschirmtaste' }),
    ['xx.json: "Home Button": "Startbildschirmtaste" is 200 px wide where there\'s room for 120 (Inter-Medium.ttf at 31 px)']);
  assert.match(check({ 'Sign Out of %s?': 'Möchtest du dich von %s abmelden?' })[0], /"Möchtest du dich von Jellyfin abmelden\?" is 390 px wide where there's room for 250/, 'with what the English had in its placeholder');
  assert.match(check({ Settings: 'Einstellungen' })[0], /"Open %s": "Open Einstellungen" is 180 px wide/, 'a text of Home+\'s in a placeholder is said in the language too');
  assert.match(check({ 'Season %d  ·  Episode %d': 'Die %2$d. Folge der %1$d. Staffel' })[0], /"Die 10\. Folge der 2\. Staffel" is 280 px wide/, 'numbered placeholders take theirs');
  assert.match(check({ 'Go to %s\nand enter the code': 'Auf dem Telefon\n%s öffnen und den Code eingeben' })[0],
    /"plex\.tv\/link öffnen und den Code eingeben" is 410 px wide where there's room for 300/, 'line by line, a placeholder moved to another line filled all the same');
  assert.match(check({ 'Home Button': '主畫面按鈕' })[0], /is 155 px wide where there's room for 120/, 'a Chinese character counts as one full width: 5 at 31 px');
  assert.deepEqual(check({ 'Home Button': 'Home 按鈕' }), [], '50 px of letters and two characters of 31');
  assert.equal(stalePlaces(where, DRAWN), 1, 'a place of words Home+ no longer has');
  const parts = new Map([...DRAWN.keys()].map((text) => [text, { parts: text === 'Settings' ? ['service'] : ['launcher', 'service'] }]));
  assert.deepEqual(unplaced(where, parts), ['%s · %d', 'Home+ %s, set up', 'Open Home+ at Startup', 'Two lines\nof words', 'of words'],
    'the launcher\'s texts drawn in none of the places (Settings is in one only as a name, and is the service\'s)');

  // Wrapped blocks check both total wrapped lines and horizontal overflow (an unbreakable word wider than the line).
  const measureWrapped = (lines) => lines.map((l) => {
    if (l.lines > 0) {
      let count = 0, widest = 0;
      for (const p of l.words.split('\n')) {
        let cur = 0;
        for (const word of p.split(/\s+/).filter(Boolean)) {
          const w = [...word].length * 10;
          if (!cur) { cur = w; count++; }
          else if (cur + 10 + w <= l.limit) cur += 10 + w;
          else { cur = w; count++; }
          if (cur > widest) widest = cur;
        }
        if (!cur) count++;
      }
      return { lines: count, width: widest };
    }
    return l.words ? [...l.words].length * 10 + 4 : 0;
  });
  const wrappedWhere = 'Inter-Medium.ttf\t26\t150x3\tGo to plex.tv/link\\nand enter the code\n';
  const checkWrapped = (strings) => checkWidths(wrappedWhere, DRAWN, { tag: 'xx', strings }, measureWrapped).problems;
  assert.deepEqual(checkWrapped({ 'Go to %s\nand enter the code': 'Open %s\ntype code' }), [], 'fits in 3 wrapped lines');
  assert.match(checkWrapped({ 'Go to %s\nand enter the code': 'Open %s right now\nand type the very long code carefully' })[0],
    /wraps to 6 lines of 150 px where there's room for 3/);
  assert.match(checkWrapped({ 'Go to %s\nand enter the code': 'WWWWWWWWWWWWWWWWWWWW' })[0],
    /has a line 200 px wide where there's room for 150/, 'an unbreakable word wider than the line is caught even when line count fits');
  assert.match(checkWrapped({ 'Go to %s\nand enter the code': '在手機上打開 %s 並輸入這組很長的驗證碼即可完成登入並繼續使用' })[0],
    /wraps to \d+ lines of 150 px where there's room for 3/, 'CJK wrapped lines are estimated at full width');
});

test('locales: the command checks the sources, and writes the made-up language where it\'s told', (t) => {
  const run = (...args) => spawnSync(process.execPath, [TOOL, ...args], { encoding: 'utf8' });
  const check = run('check');
  assert.equal(check.status, 0, check.stderr);
  assert.match(check.stdout, /^\d+ texts: \d+ in the launcher, \d+ in the service, \d+ in the overlay; \d+ languages?: ok$/m);
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-locales-'));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  assert.equal(run('pseudo', dir).status, 0);
  const made = lang.read(path.join(dir, 'qps.json'));
  assert.equal(made.tag, 'qps');
  assert.deepEqual(made.dropped, [], 'every entry of it can be used');
  const width = run('check', '--width');
  assert.equal(width.status, 1, 'measuring takes the program that does it');
  assert.match(width.stderr, /--width takes the program that measures/);
  assert.equal(run().status, 2, 'no command: how to use it');
  assert.match(run().stderr, /node tools\/locales\.mjs check/);
});
