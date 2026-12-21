/* The language the service starts in: `language` in config.json names a file in the app's assets/locales, or
 * it's English; the tag in use is written for the launcher, which reads it before it can ask; and the Control
 * Center over other apps, which can't read a file, is sent its own words with each launch. The real
 * service on the preview harness's stand-in webOS. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, until } = require('./helpers');

const ROOT = path.join(__dirname, '..');
const windows = process.platform === 'win32' && 'the TV\'s: links to the panel\'s files'; /* a reason to skip */
const LAUNCH = 'luna://com.webos.service.systemUIManager/launch';
// a language of a few texts: the service's (a control's name), the panel's own, and one both say
const GERMAN = { name: 'Deutsch', status: 'draft', strings: {
  'Power Off': 'Ausschalten', 'Control Center': 'Kontrollzentrum', Cancel: 'Abbrechen', Settings: 'Einstellungen',
  'No room for %s': 'Für %1$s ist kein Platz'
} };
let dir;

// A service of its own, as the TV would start it with this in config.json's `language` (none: nothing there); env:
// more of the stand-in webOS's settings
async function start(language, t, env) {
  const home = fs.mkdtempSync(path.join(dir, 'tv-'));
  fs.writeFileSync(path.join(home, 'apps.txt'), 'netflix|Netflix,youtube|YouTube');
  const app = path.join(home, 'app'); /* the installed app folder, with the panel's QML */
  fs.mkdirSync(path.join(app, 'qml'), { recursive: true });
  for (const f of fs.readdirSync(path.join(ROOT, 'native/qml')).filter((n) => n.endsWith('.qml'))) {
    fs.copyFileSync(path.join(ROOT, 'native/qml', f), path.join(app, 'qml', f));
  }
  fs.mkdirSync(path.join(home, 'frames'));
  const svc = await startService(home, Object.assign({
    HOMEPLUS_APP_DIR: app,
    HOMEPLUS_FRAMES_DIR: path.join(home, 'frames'),
    HOMEPLUS_LOCALES_DIR: path.join(dir, 'locales'),
    HOMEPLUS_LANGUAGE_FILE: path.join(home, 'language'),
    HOMEPLUS_PREVIEW_LUNA_LOG: path.join(home, 'luna.log'),
    HOMEPLUS_PREVIEW_FOREGROUND: 'netflix' /* an app is in front: the Settings key opens the panel over it */
  }, language ? { HOMEPLUS_PREVIEW_LANGUAGE: language } : {}, env));
  t.after(() => svc.stop());
  return Object.assign(svc, {
    home,
    said: () => fs.readFileSync(path.join(home, 'language'), 'utf8'), /* what the launcher reads */
    log: () => fs.readFileSync(path.join(home, 'service.log'), 'utf8'),
    forget: () => fs.unlinkSync(path.join(home, 'language')),
    config: () => JSON.parse(fs.readFileSync(path.join(home, 'config', 'config.json'), 'utf8')),
    luna: () => fs.readFileSync(path.join(home, 'luna.log'), 'utf8'), /* what the stand-in webOS was asked, and what its subscriptions said */
    title: async (id) => (await svc.call('GET', '/api/control')).json.catalog.find((c) => c.id === id).title,
    async panel() { /* the parameters the panel is launched with */
      assert.deepEqual((await svc.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
      const launches = fs.readFileSync(path.join(home, 'luna.log'), 'utf8').split('\n').filter(Boolean).map((l) => JSON.parse(l)).filter((c) => c.uri === LAUNCH);
      await svc.call('POST', '/api/overlay', { body: { event: 'closed' } });
      return launches[launches.length - 1].params.params;
    }
  });
}

test.before(() => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-language-'));
  fs.mkdirSync(path.join(dir, 'locales'));
  fs.writeFileSync(path.join(dir, 'locales', 'de.json'), JSON.stringify(GERMAN));
  fs.writeFileSync(path.join(dir, 'locales', 'it.json'), '{"name": "Italiano", "strings": '); /* cut short */
  fs.writeFileSync(path.join(dir, 'locales', 'fr.json'), JSON.stringify({ name: 'Français', status: 'checked', strings: { 'Power Off': 'Éteindre' } })); /* a native speaker has read it */
});

test.after(() => {
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('language: none chosen, and Home+ is in English', async (t) => {
  const svc = await start('', t);
  assert.equal(svc.said(), 'en', 'the launcher is told so');
  assert.equal(await svc.title('power'), 'Power Off');
  svc.forget(); /* (installing the launcher replaces its folder) */
  await svc.call('GET', '/api/status', { auth: false });
  assert.equal(svc.said(), 'en', 'written again when the launcher asks how Home+ is, as its token is');
});

test('language: the files the launcher reads are written when they aren\'t right, and left alone when they are', async (t) => {
  const svc = await start('', t), files = ['language', 'api-token'].map((n) => path.join(svc.home, n));
  const asked = async () => { await svc.call('GET', '/api/status', { auth: false }); return files.map((f) => fs.statSync(f).ino); };
  const first = await asked(), right = files.map((f) => fs.readFileSync(f, 'utf8'));
  assert.deepEqual(await asked(), first, 'the same files: each start of the launcher asks, and nothing has to be written');
  files.forEach((f) => fs.writeFileSync(f, 'xx'));
  await asked();
  assert.deepEqual(files.map((f) => fs.readFileSync(f, 'utf8')), right, 'others are put right');
  if (windows) return;
  const others = files.map((f) => { /* a link in its place, to a file that says the same */
    const other = `${f}-elsewhere`;
    fs.renameSync(f, other);
    fs.symlinkSync(other, f);
    return other;
  });
  await asked();
  assert.ok(files.every((f) => fs.lstatSync(f).isFile()), 'a link is replaced');
  assert.deepEqual(others.map((f) => fs.readFileSync(f, 'utf8')), right, 'and not followed');
});

test('language: the panel over other apps is sent no words in English', { skip: windows }, async (t) => {
  const svc = await start('', t);
  const p = await svc.panel();
  assert.ok(!('words' in p), 'its launch is what it was');
  assert.equal(p.state.catalog.find((c) => c.id === 'power').title, 'Power Off');
});

test('language: one with a file, and what the service says is in it', async (t) => {
  const svc = await start('de', t);
  assert.equal(svc.said(), 'de', 'the launcher is told its tag');
  assert.equal(await svc.title('power'), 'Ausschalten');
  assert.equal(await svc.title('screenOff'), 'Screen Off', 'a text the language lacks stays English');
  assert.ok(!svc.log().includes(' language '), 'nothing to report');
});

test('language: the panel over other apps is sent its own words', { skip: windows }, async (t) => {
  const svc = await start('de', t);
  const p = await svc.panel();
  assert.deepEqual(p.words, { 'Control Center': 'Kontrollzentrum', Cancel: 'Abbrechen', Settings: 'Einstellungen', 'No room for %s': 'Für %1$s ist kein Platz' },
    'the texts its QML looks up, and no others: a control\'s name comes in its state');
  assert.equal(p.state.catalog.find((c) => c.id === 'power').title, 'Ausschalten');
});

test('language: one with no file that can be used is English', async (t) => {
  for (const tag of ['pl', 'it', '../locales/de', 'auto']) { /* none; cut short; a path; the TV's own, which nothing reads yet */
    const svc = await start(tag, t);
    assert.equal(svc.said(), 'en', `${tag}: the launcher is told English`);
    assert.equal(await svc.title('power'), 'Power Off', tag);
    assert.equal(svc.log().includes(` language ${tag} has no file that can be used: English\n`), tag !== 'auto', `${tag}: the log says why, where there's a why`);
    await svc.stop();
  }
});

const says = (ui) => ({ returnValue: true, settings: { localeInfo: { locales: { UI: ui, TV: 'en-GB' }, clock: 'locale' } } }); /* settingsservice, of the TV's language */
const LIST = [{ tag: 'de', name: 'Deutsch', status: 'draft' }, { tag: 'en', name: 'English', status: 'checked' }, { tag: 'fr', name: 'Français', status: 'checked' }];
// the next of the service's events that is this one (one nobody was listening for is kept 3 s)
async function hears(svc, name) {
  for (const till = Date.now() + 10000; Date.now() < till;) {
    if ((await svc.call('GET', '/api/events')).json.events.includes(name)) return true;
  }
  return false;
}

test('language: Automatic is the TV\'s language, where a native speaker has checked it', async (t) => {
  const french = await start('', t, { HOMEPLUS_PREVIEW_TV_LANGUAGE: 'fr-CA' });
  await until(() => french.said() === 'fr', 8000, 'the TV\'s language, whatever its region');
  assert.equal(await french.title('power'), 'Éteindre');
  assert.equal((await french.call('GET', '/api/status', { auth: false })).json.language, 'fr', 'said with how Home+ is: the launcher asks that first');
  assert.deepEqual((await french.call('GET', '/api/language')).json, { language: 'fr', choice: 'auto', tv: 'fr-CA', languages: LIST },
    'the language in use, what\'s picked, the TV\'s, and the languages there are by their own names, English among them');
  assert.match(french.log(), / the TV is in fr-CA\n/);

  const german = await start('', t, { HOMEPLUS_PREVIEW_TV_LANGUAGE: 'de-DE' }); /* a draft, on a German TV */
  await until(() => german.log().includes(' the TV is in de-DE\n'), 8000, 'the TV says');
  assert.equal(german.said(), 'en', 'a draft is never used unasked');
  assert.equal(await german.title('power'), 'Power Off');
  assert.deepEqual((await german.call('GET', '/api/language')).json,
    { language: 'en', choice: 'auto', tv: 'de-DE', languages: LIST, offer: { tag: 'de', name: 'Deutsch' } });

  const norwegian = await start('auto', t, { HOMEPLUS_PREVIEW_TV_LANGUAGE: 'nb-NO' });
  await until(() => norwegian.log().includes(' the TV is in nb-NO\n'), 8000, 'the TV says');
  assert.equal(norwegian.said(), 'en', 'a language Home+ doesn\'t have');
});

test('language: one picked in Settings stays whatever the TV says, a draft too, and Automatic goes back to the TV\'s', async (t) => {
  const svc = await start('', t, { HOMEPLUS_PREVIEW_TV_LANGUAGE: 'fr-FR' });
  await until(() => svc.said() === 'fr', 8000, 'the TV\'s language');
  const pick = (language) => svc.call('POST', '/api/language', { body: { language } });
  let told = hears(svc, 'language');
  assert.deepEqual((await pick('de')).json, { language: 'de', choice: 'de', tv: 'fr-FR', languages: LIST }, 'a draft can be picked');
  assert.equal(await told, true, 'the launcher is told at once');
  assert.equal(svc.said(), 'de', 'and its file says so for its next start');
  assert.equal(await svc.title('power'), 'Ausschalten');
  assert.equal(svc.config().language, 'de', 'kept');
  assert.equal((await pick('en')).json.language, 'en', 'English can be picked on a TV in another language');
  assert.equal(await svc.title('power'), 'Power Off');
  told = hears(svc, 'language');
  assert.deepEqual((await pick('auto')).json, { language: 'fr', choice: 'auto', tv: 'fr-FR', languages: LIST });
  assert.equal(await told, true);
  assert.equal(svc.said(), 'fr');
  for (const language of ['pl', 'it', '../locales/de', '', undefined, 42]) { /* none; cut short; a path; nothing */
    const r = await pick(language);
    assert.deepEqual([r.status, r.json], [500, { returnValue: false, errorText: 'no such language' }], `${language} is refused`);
  }
  assert.equal(svc.config().language, 'auto', 'and nothing changed');
  assert.equal(svc.said(), 'fr');
});

test('language: the TV\'s language changes while Home+ runs', async (t) => {
  const svc = await start('', t, { HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({ getSystemSettings: [
    [0, says('en-US')], [300, says('fr-FR')],
    [500, { returnValue: true, settings: { localeInfo: { clock: '24' } } }], /* something else of it changed, and that's all it says */
    [700, { returnValue: false, errorText: 'denied' }], [800, { returnValue: false, errorText: 'denied' }]
  ] }) });
  await until(() => svc.luna().split('"errorText":"denied"').length === 3, 8000, 'the TV has said it all');
  assert.deepEqual((await svc.call('GET', '/api/language')).json, { language: 'fr', choice: 'auto', tv: 'fr-FR', languages: LIST },
    'what the TV last said, whatever came after');
  const log = svc.log().split('\n').map((l) => l.replace(/^\S+ /, '')).filter((l) => /the TV|Home\+ is in/.test(l));
  assert.deepEqual(log, ['the TV is in en-US', 'the TV is in fr-FR', 'Home+ is in fr now', 'the TV didn\'t say which language it\'s in: denied'],
    'English till the TV says otherwise, and a refusal said once');
  assert.equal(svc.said(), 'fr', 'the launcher\'s file too');
  assert.equal(await svc.title('power'), 'Éteindre');

  const picked = await start('de', t, { HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({ getSystemSettings: [[0, says('en-US')], [300, says('fr-FR')]] }) });
  await until(() => picked.log().includes(' the TV is in fr-FR\n'), 8000, 'the TV changes');
  assert.equal(picked.said(), 'de', 'a language picked by hand stays');
  assert.deepEqual((await picked.call('GET', '/api/language')).json, { language: 'de', choice: 'de', tv: 'fr-FR', languages: LIST });
});

test('language: a draft matching the TV\'s language is offered once, and either answer is remembered', async (t) => {
  /* Keep English: marks offered, leaves choice on auto, and never offers again */
  const keep = await start('', t, { HOMEPLUS_PREVIEW_TV_LANGUAGE: 'de-AT' });
  await until(() => keep.log().includes(' the TV is in de-AT\n'), 8000, 'the TV says');
  assert.deepEqual((await keep.call('GET', '/api/language')).json.offer, { tag: 'de', name: 'Deutsch' });
  const kept = await keep.call('POST', '/api/language', { body: { offered: true } });
  assert.deepEqual(kept.json, { language: 'en', choice: 'auto', tv: 'de-AT', languages: LIST }, 'offer cleared, still on Automatic');
  assert.equal(keep.config().languageOffered, true, 'remembered in config');
  assert.equal(keep.config().language, undefined, 'choice left on Automatic for when the language is checked');

  /* Use draft: picks it, marks offered, and switching back to Automatic doesn't re-offer */
  const use = await start('', t, { HOMEPLUS_PREVIEW_TV_LANGUAGE: 'de-DE' });
  await until(() => use.log().includes(' the TV is in de-DE\n'), 8000, 'the TV says');
  let told = hears(use, 'language');
  const picked = await use.call('POST', '/api/language', { body: { language: 'de', offered: true } });
  assert.deepEqual(picked.json, { language: 'de', choice: 'de', tv: 'de-DE', languages: LIST });
  assert.equal(await told, true);
  assert.equal(use.said(), 'de');
  assert.equal(use.config().languageOffered, true);
  assert.deepEqual((await use.call('POST', '/api/language', { body: { language: 'auto' } })).json,
    { language: 'en', choice: 'auto', tv: 'de-DE', languages: LIST }, 'no second offer after returning to Automatic');

  /* TV switches from English to a draft while running: launcher is notified so it sees the offer */
  const later = await start('', t, { HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({
    getSystemSettings: [[0, says('en-US')], [300, says('de-DE')]]
  }) });
  assert.equal(await hears(later, 'language'), true, 'emits language event when an offer appears');
  assert.deepEqual((await later.call('GET', '/api/language')).json.offer, { tag: 'de', name: 'Deutsch' });
});
