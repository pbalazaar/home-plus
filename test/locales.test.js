/* tools/locales.mjs: the texts Home+ looks up, the check of a language's file, and the made-up language.
 * (The tool runs on the Node that builds Home+, never on the TV's: so does this file.) */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');

const ROOT = path.join(__dirname, '..');
const TOOL = path.join(ROOT, 'tools', 'locales.mjs');
const lang = require(path.join(ROOT, 'service', 'lang')); /* (by path: this file isn't one of those that run on the TV's Node) */
const tool = () => import(TOOL);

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
    'Remote', 'What the Home, Settings and Input buttons open.', 'Indigo', 'Tinted', 'Large', '“%s” is in %s’s Continue Watching',
    'Scan this with your phone, or go to %s\nand enter the code below.', 'Setting Up Home+']) {
    assert.ok(texts.has(text), `"${text}"`);
  }
  for (const name of ['Home+', 'Stremio', 'Jellyfin', 'Plex', 'YouTube', 'TMDB']) assert.ok(!texts.has(name), `${name} is a name, the same in every language`);
  for (const [text] of texts) assert.ok(lang.specs(text), `"${text}" could have a translation`);
  assert.match(texts.get('Cancel').where[0], /^native\/src\/\w+\.c:\d+$/, 'and where each is');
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
  assert.equal(run().status, 2, 'no command: how to use it');
  assert.match(run().stderr, /node tools\/locales\.mjs check/);
});
