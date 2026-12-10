'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const remove = require('../service/remove');
const { freshRequire } = require('./helpers');

const CASES = JSON.parse(fs.readFileSync(path.join(__dirname, 'fixtures', 'placeholders.json'), 'utf8'));

function folder(t, files) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-lang-'));
  t.after(() => remove.rmSync(dir, { recursive: true, force: true }));
  for (const name of Object.keys(files)) {
    fs.writeFileSync(path.join(dir, name), typeof files[name] === 'string' ? files[name] : JSON.stringify(files[name]));
  }
  return dir;
}

const GERMAN = {
  name: 'Deutsch',
  status: 'draft',
  strings: {
    'Home Button': 'Home-Taste',
    'Sign Out of %s?': 'Von %s abmelden?',
    '%s  ·  %d min left': 'noch %2$d Min.  ·  %1$s',
    'Remove %s?': 'Entfernen?',
    Sounds: '',
    Clock: 7,
    '': 'nothing',
    About: 'a'.repeat(2001),
    Off: 'Aus',
    constructor: 'Konstruktor'
  }
};

test('lang: with no language a text is itself, and its placeholders are filled', () => {
  const lang = freshRequire('../service/lang');
  assert.equal(lang.tag(), 'en');
  assert.equal(lang.tr('Home Button'), 'Home Button');
  assert.equal(lang.tn('Picture Mode'), 'Picture Mode');
  assert.equal(lang.tr('Sign Out of %s?', 'Plex'), 'Sign Out of Plex?');
  assert.equal(lang.tr('%s  ·  %d min left', 'Dune', 42), 'Dune  ·  42 min left');
  assert.equal(lang.tr('%d%% of %s', 50, 'it'), '50% of it');
  assert.equal(lang.tr('100% yours'), '100% yours', 'a text with nothing to fill is left as it is');
  assert.equal(lang.tr(undefined), undefined);
  assert.equal(lang.tr('toString'), 'toString', 'a text named as something every object has');
  assert.equal(lang.words(['Home Button']), null, 'English: the overlay is handed no words');
});

test('lang: a language\'s texts are used, and what it lacks or gets wrong stays English', (t) => {
  const lang = freshRequire('../service/lang');
  const dir = folder(t, { 'de.json': GERMAN });
  assert.equal(lang.use('de', dir), true);
  assert.equal(lang.tag(), 'de');
  assert.equal(lang.tr('Home Button'), 'Home-Taste');
  assert.equal(lang.tr('Sign Out of %s?', 'Plex'), 'Von Plex abmelden?');
  assert.equal(lang.tr('%s  ·  %d min left', 'Dune', 42), 'noch 42 Min.  ·  Dune', 'numbered placeholders, in the translation\'s order');
  assert.equal(lang.tr('Remove %s?', 'Plex'), 'Remove Plex?', 'a translation without its English\'s placeholder');
  assert.equal(lang.tr('Sounds'), 'Sounds', 'an empty translation');
  assert.equal(lang.tr('Clock'), 'Clock', 'a translation that isn\'t text');
  assert.equal(lang.tr('About'), 'About', 'a translation over the longest allowed');
  assert.equal(lang.tr('On'), 'On', 'a text the language lacks');
  assert.equal(lang.tr('constructor'), 'Konstruktor');
  assert.equal(lang.tr('hasOwnProperty'), 'hasOwnProperty');
  assert.deepEqual(lang.words(['Home Button', 'On', 'Off']), { 'Home Button': 'Home-Taste', Off: 'Aus' });

  /* an error the screen will say: English in its message, for the log */
  const e = lang.problem('Sign Out of %s?', 'Plex');
  assert.ok(e instanceof Error);
  assert.equal(e.message, 'Sign Out of Plex?');
  assert.equal(lang.shown(e), 'Von Plex abmelden?');
  assert.equal(lang.shown(lang.problem('Off')), 'Aus', 'one with nothing to fill in');
  assert.equal(lang.problem('100% sure').message, '100% sure', '(and then a % is only a %)');
  assert.equal(lang.shown(new Error(lang.tn('Home Button'))), 'Home-Taste', 'any other error: its message, looked up');
  assert.equal(lang.shown(new Error('ECONNREFUSED 10.0.0.2')), 'ECONNREFUSED 10.0.0.2', 'a reason from elsewhere, as it came');
  assert.equal(lang.shown(null), null);

  const read = lang.read(path.join(dir, 'de.json'));
  assert.deepEqual([read.tag, read.name, read.status], ['de', 'Deutsch', 'draft']);
  assert.deepEqual(Object.keys(read.strings).sort(), ['%s  ·  %d min left', 'Home Button', 'Off', 'Sign Out of %s?', 'constructor']);
  assert.deepEqual(read.dropped.map((d) => d.english).sort(), ['', 'About', 'Clock', 'Remove %s?', 'Sounds']);

  assert.equal(lang.use('en', dir), true);
  assert.equal(lang.tr('Home Button'), 'Home Button', 'back to English');
  lang.use('de', dir);
  assert.equal(lang.use(undefined, dir), true);
  assert.equal(lang.tag(), 'en', 'no language named: English');
});

test('lang: a file that can\'t be used is English', (t) => {
  const lang = freshRequire('../service/lang');
  const dir = folder(t, {
    'de.json': GERMAN,
    'fr.json': '{"name":"Français","strings":[',
    'it.json': { name: 'Italiano' },
    'es.json': [],
    'ca.json': { strings: ['On'] },
    'nl.json': `{"strings":{"On":"Aan"}}${' '.repeat(600 * 1024)}`,
    'sv.json': { strings: { On: 'På' } }
  });
  fs.mkdirSync(path.join(dir, 'inner'));
  fs.writeFileSync(path.join(dir, 'inner', 'pl.json'), JSON.stringify({ strings: { On: 'Wł.' } }));
  for (const tag of ['fr', 'it', 'es', 'ca', 'nl', 'hu', 'inner/pl', '../de', 'de.json', 'd', 'a-very-long-tag-nobody-uses', 'de-', 42]) {
    lang.use('de', dir);
    assert.equal(lang.use(tag, dir), false, `${tag} is refused`);
    assert.equal(lang.tr('Home Button'), 'Home Button', `after ${tag}, English`);
    assert.equal(lang.tag(), 'en');
  }
  assert.throws(() => lang.read(path.join(dir, 'nl.json')), /over 524288 bytes/);
  assert.throws(() => lang.read(path.join(dir, 'it.json')), /no "strings"/);
  const swedish = lang.read(path.join(dir, 'sv.json'));
  assert.deepEqual([swedish.name, swedish.status], ['sv', 'draft'], 'a file that doesn\'t say is a draft under its tag');
  assert.equal(lang.read(folder(t, { 'de.json': Object.assign({}, GERMAN, { status: 'checked' }) }) + '/de.json').status, 'checked');
});

test('lang: the placeholder rule, on the list the launcher\'s is tested with', () => {
  const { sameFormat } = freshRequire('../service/lang');
  assert.ok(CASES.length >= 30);
  for (const c of CASES) {
    assert.equal(sameFormat(c.english, c.translation), c.ok, `"${c.translation}" for "${c.english}": ${c.why}`);
  }
  assert.equal(sameFormat('On', undefined), false);
});

test('lang: the texts a source asks for by name', () => {
  const { textsIn } = freshRequire('../service/lang');
  const source = [
    'const a = tr(\'Home Button\');',
    'row(tr("Clock"), tr(on ? \'On\' : "Off"), tr(e.title));',
    'toast(tr(\'“%s” is in %s’s Continue Watching\', name, \'Stremio\'));',
    'const b = { title: tn(\'Picture Mode\'), text: view.tr("Can\\\'t do that\\nyet \\u00b7 sorry") };',
    'const c = tr(\'One text \' +',
    '  "over two lines");',
    'const d = str(\'not a text\') + filter(\'nor this\') + tr(names[\'key\']);',
    'function tr(english) { return english; }',
    'tr(\'Home Button\');'
  ].join('\n');
  assert.deepEqual(textsIn(source, ['tr', 'tn']), [
    'Home Button', 'Clock', 'On', 'Off', '“%s” is in %s’s Continue Watching', 'Picture Mode',
    'Can\'t do that\nyet · sorry', 'One text over two lines'
  ]);
  assert.deepEqual(textsIn(source, ['tn']), ['Picture Mode']);

  /* a call written in a comment asks for nothing; what looks like a comment inside a string, a template or a
   * regular expression isn't one */
  const commented = [
    '// as in tr(\'A comment\'s example\')',
    'const a = tr(\'Kept\'); // tr("After the code")',
    '/* tr("In a block")',
    ' * tn(\'...\') */ const b = tr("After a block");',
    'const c = get(\'http://tv/\') + tr(\'After a link\');',
    'const d = `${base}//x` + tr(\'After a template\');',
    'const e = s.replace(/https?:\\/\\//, \'\') + tr(\'After an expression\');',
    'const f = s.replace(/[\'"/]/g, \'\').split(/\\s*\\/\\/\\s*/) + tr(\'After quotes in one\');',
    'const g = total / 2 / parts + tr(\'After a division\'); // it\'s tr(\'Not this\')',
    'const h = it\'s + tr(\'After a stray apostrophe\');'
  ].join('\n');
  assert.deepEqual(textsIn(commented, ['tr', 'tn']), ['Kept', 'After a block', 'After a link', 'After a template', 'After an expression',
    'After quotes in one', 'After a division', 'After a stray apostrophe']);
  assert.deepEqual(textsIn('tr("Open") /* tr("never closed")', ['tr']), ['Open']);
});

test('lang: the overlay\'s own texts are the ones its QML looks up', (t) => {
  const lang = freshRequire('../service/lang');
  const dir = folder(t, {
    'Panel.qml': 'Item {\n  function tr(s) { return s }\n  Text { text: view.tr("Settings") }\n  Text { text: tr(edit ? "Done" : "Edit") }\n}\n',
    'Other.qml': 'Text { text: view.tr("Settings") + view.tr("Close All") }\n',
    'notes.txt': 'tr("Not QML")'
  });
  assert.deepEqual(lang.qmlTexts(dir), ['Settings', 'Close All', 'Done', 'Edit']);
  const real = lang.qmlTexts(path.join(__dirname, '..', 'native', 'qml'));
  assert.ok(real.length === new Set(real).size, 'each text once');
});

const HAS = [
  { tag: 'de', name: 'Deutsch', status: 'checked' },
  { tag: 'it', name: 'Italiano', status: 'draft' },
  { tag: 'pt-BR', name: 'Português (Brasil)', status: 'checked' },
  { tag: 'zh-Hans', name: '简体中文', status: 'checked' },
  { tag: 'zh-Hant', name: '繁體中文', status: 'checked' }
];

test('lang: the language a TV\'s menu language gives', () => {
  const lang = freshRequire('../service/lang');
  const gives = (tv) => lang.choose('auto', tv, HAS);
  /* the design's table */
  assert.equal(gives('de-AT'), 'de', 'a language whatever its region');
  assert.equal(gives('pt-PT'), 'pt-BR', 'the one Portuguese there is');
  assert.equal(gives('zh-TW'), 'zh-Hant');
  assert.equal(gives('zh-HK'), 'zh-Hant');
  assert.equal(gives('zh-CN'), 'zh-Hans');
  assert.equal(gives('zh-SG'), 'zh-Hans');
  assert.equal(gives('nb-NO'), 'en', 'a language Home+ doesn\'t have');
  assert.equal(gives('it-IT'), 'en', 'a draft is never used unasked');
  /* and around it */
  assert.equal(gives('de'), 'de');
  assert.equal(gives('DE_de'), 'de', 'however it\'s written');
  assert.equal(gives('pt-BR'), 'pt-BR');
  assert.equal(gives('zh-MO'), 'zh-Hant');
  assert.equal(gives('zh-Hant-CN'), 'zh-Hant', 'the script says, before the region');
  assert.equal(gives('zh-Hans-TW'), 'zh-Hans');
  assert.equal(gives('zh'), 'zh-Hans');
  assert.equal(gives('en-US'), 'en');
  for (const tv of ['', '-', undefined, null, 42, {}, 'dex', 'd']) assert.equal(gives(tv), 'en', `${JSON.stringify(tv)}: English`);
  assert.equal(lang.choose(undefined, 'de-DE', HAS), 'de', 'nothing picked is Automatic');
  assert.equal(lang.choose('auto', 'de-DE', []), 'en', 'no languages: English');
  assert.equal(lang.forTv('it-CH', HAS).tag, 'it', 'the language a TV\'s goes with, a draft too (for offering it)');
  assert.equal(lang.forTv('nb-NO', HAS), undefined);
  /* two files of one language: the region's, else the first */
  const two = HAS.concat([{ tag: 'pt-PT', name: 'Português (Portugal)', status: 'checked' }]);
  assert.equal(lang.choose('auto', 'pt-PT', two), 'pt-PT');
  assert.equal(lang.choose('auto', 'pt-AO', two), 'pt-BR');
});

test('lang: a draft matching the TV\'s language is offered once while Automatic is on', () => {
  const lang = freshRequire('../service/lang');
  assert.deepEqual(lang.offer('auto', 'it-CH', HAS, false), HAS[1], 'unoffered draft under Automatic');
  assert.deepEqual(lang.offer(undefined, 'it-IT', HAS, false), HAS[1], 'nothing picked is Automatic');
  assert.equal(lang.offer('auto', 'it-IT', HAS, true), null, 'offered once only');
  assert.equal(lang.offer('en', 'it-IT', HAS, false), null, 'English picked by hand: no offer');
  assert.equal(lang.offer('it', 'it-IT', HAS, false), null, 'draft already picked: no offer');
  assert.equal(lang.offer('auto', 'de-DE', HAS, false), null, 'checked language: Automatic already uses it');
  assert.equal(lang.offer('auto', 'nb-NO', HAS, false), null, 'no matching language');
});

test('lang: a language picked by hand stays, whatever the TV says', () => {
  const lang = freshRequire('../service/lang');
  assert.equal(lang.choose('it', 'de-DE', HAS), 'it', 'a draft can be picked');
  assert.equal(lang.choose('de', 'nb-NO', HAS), 'de');
  assert.equal(lang.choose('en', 'de-DE', HAS), 'en', 'English can be picked too');
  assert.equal(lang.choose('fr', 'de-DE', HAS), 'de', 'one whose file is gone: as Automatic');
  assert.equal(lang.choose('fr', 'it-IT', HAS), 'en');
  for (const picked of ['', 42, null, {}, '../de', 'DE']) assert.equal(lang.choose(picked, 'de-DE', HAS), 'de', `${JSON.stringify(picked)} is no choice: Automatic`);
});

test('lang: the languages Home+ has: English and a folder\'s, by their own names', (t) => {
  const lang = freshRequire('../service/lang');
  const dir = folder(t, {
    'de.json': Object.assign({}, GERMAN, { tmdb: 'de-DE' }),
    'cs.json': { name: 'Čeština', status: 'checked', tmdb: 'cs-CZ', strings: { On: 'Zap.' } },
    'ca.json': { name: 'Català', tmdb: 'catalan', strings: {} },
    'zh-Hant.json': { name: '繁體中文', strings: {} },
    'fr.json': '{"name":"Français","strings":[',
    'notes.txt': 'not a language',
    'x.json': { name: 'X', strings: {} },
    'en.json': { name: 'English (other)', strings: { On: 'on' } } /* English is the texts themselves: no file is it */
  });
  assert.deepEqual(lang.languages(dir), [
    { tag: 'ca', name: 'Català', status: 'draft', tmdb: 'en-US' },
    { tag: 'cs', name: 'Čeština', status: 'checked', tmdb: 'cs-CZ' },
    { tag: 'de', name: 'Deutsch', status: 'draft', tmdb: 'de-DE' },
    { tag: 'en', name: 'English', status: 'checked', tmdb: 'en-US' },
    { tag: 'zh-Hant', name: '繁體中文', status: 'draft', tmdb: 'en-US' }
  ], 'English, and the files that can be used; TMDB is asked in English where a file names no tag');
  assert.deepEqual(lang.languages(path.join(dir, 'none')).map((l) => l.tag), ['en'], 'no folder: English alone');
  assert.equal(lang.choose('auto', 'cs-CZ', lang.languages(dir)), 'cs');
  assert.equal(lang.choose('auto', 'en-GB', lang.languages(dir)), 'en');
  assert.equal(lang.choose('en', 'cs-CZ', lang.languages(dir)), 'en');
  /* a file that changes is read again, one that goes is gone, one that comes is there */
  fs.writeFileSync(path.join(dir, 'de.json'), JSON.stringify(Object.assign({}, GERMAN, { status: 'checked', name: 'Deutsch (neu)' })));
  fs.unlinkSync(path.join(dir, 'cs.json'));
  fs.writeFileSync(path.join(dir, 'fr.json'), JSON.stringify({ name: 'Français', strings: {} }));
  assert.deepEqual(lang.languages(dir).map((l) => `${l.tag} ${l.name} ${l.status}`), ['ca Català draft', 'de Deutsch (neu) checked', 'en English checked', 'fr Français draft', 'zh-Hant 繁體中文 draft']);
  /* what TMDB is asked in goes with the language in use */
  assert.equal(lang.tmdb(), 'en-US');
  fs.writeFileSync(path.join(dir, 'de.json'), JSON.stringify(Object.assign({}, GERMAN, { tmdb: 'de-DE' })));
  assert.equal(lang.use('de', dir), true);
  assert.equal(lang.tmdb(), 'de-DE');
  lang.use('ca', dir);
  assert.equal(lang.tmdb(), 'en-US');
  lang.use('de', dir);
  lang.use('en', dir);
  assert.equal(lang.tmdb(), 'en-US');
});
