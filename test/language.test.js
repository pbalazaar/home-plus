/* The language the service starts in: `language` in config.json names a file in the app's assets/locales, or
 * it's English; the tag in use is written for the launcher, which reads it before it can ask; and the Control
 * Center over other apps, which can't read a file, is sent its own words with each launch. The real
 * service.js on the preview harness's stand-in webOS. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService } = require('./helpers');

const ROOT = path.join(__dirname, '..');
const windows = process.platform === 'win32' && 'the TV\'s: links to the panel\'s files'; /* a reason to skip */
const LAUNCH = 'luna://com.webos.service.systemUIManager/launch';
// a language of a few texts: the service's (a control's name), the panel's own, and one both say
const GERMAN = { name: 'Deutsch', status: 'draft', strings: {
  'Power Off': 'Ausschalten', 'Control Center': 'Kontrollzentrum', Cancel: 'Abbrechen', Settings: 'Einstellungen',
  'No room for %s': 'Für %1$s ist kein Platz'
} };
let dir;

// A service of its own, as the TV would start it with this in config.json's `language` (none: nothing there)
async function start(language, t) {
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
  }, language ? { HOMEPLUS_PREVIEW_LANGUAGE: language } : {}));
  t.after(() => svc.stop());
  return Object.assign(svc, {
    said: () => fs.readFileSync(path.join(home, 'language'), 'utf8'), /* what the launcher reads */
    log: () => fs.readFileSync(path.join(home, 'service.log'), 'utf8'),
    forget: () => fs.unlinkSync(path.join(home, 'language')),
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
