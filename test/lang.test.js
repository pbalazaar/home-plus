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
