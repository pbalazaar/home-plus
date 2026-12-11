/* The service says its own words in the language in use: what the launcher and the overlay show as it comes
 * (the Control Center's names and values, Settings' pages, the update notice, a video's note, the phone's keys
 * page, an error the screen says). Each is made when it's asked for, so a change of language needs no restart.
 * The language here is every text the service's sources ask for, between ‹ and ›: a word that comes out
 * without them was never looked up. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const remove = require('../service/remove');
const lang = require('../service/lang'); /* (the one the service's modules hold: not loaded afresh) */
const createControl = require('../service/control');
const createSettings = require('../service/settings');
const createYouTube = require('../service/youtube');
const { createUpdates } = require('../service/updates');
const { requestOptions } = require('../service/net');
const { freshRequire, sleep } = require('./helpers');

const SERVICE = path.join(__dirname, '..', 'service');
/* never texts: what's another's name, and what the stand-in TV below calls its own things */
const NAMES = ['Home+', 'HDMI ARC', 'Stremio', 'Trakt', 'TMDB', 'Jellyfin', 'Plex', 'Emby', 'YouTube'];
const elsewhere = (s) => s === '' || NAMES.indexOf(s) >= 0 || /^(tv:|Home\+ \d)/.test(s) || /^\d+$/.test(s);
const SHOWN = ['title', 'name', 'value', 'group', 'label', 'about', 'body', 'desc', 'summary', 'message'];

/* every word of an answer that a screen shows: [where, the word] */
function words(o, where, out) {
  out = out || [];
  if (Array.isArray(o)) o.forEach((v, i) => words(v, `${where}[${i}]`, out));
  else if (o && typeof o === 'object') {
    for (const k of Object.keys(o)) {
      if (typeof o[k] === 'string' && SHOWN.indexOf(k) >= 0) out.push([`${where}.${k}`, o[k]]);
      else words(o[k], `${where}.${k}`, out);
    }
  }
  return out;
}

/* A language with every text of the service's, each between ‹ and › with its placeholders as they were. */
function everyText(t) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-words-'));
  t.after(() => remove.rmSync(dir, { recursive: true, force: true }));
  const strings = {};
  for (const file of fs.readdirSync(SERVICE).filter((f) => f.endsWith('.js'))) {
    for (const text of lang.textsIn(fs.readFileSync(path.join(SERVICE, file), 'utf8'), ['tr', 'tn', 'problem'])) strings[text] = `‹${text}›`;
  }
  fs.writeFileSync(path.join(dir, 'qps.json'), JSON.stringify({ name: 'Every text', status: 'draft', strings }));
  return { dir, count: Object.keys(strings).length };
}

/* A stand-in TV for the Control Center. What's the TV's own starts "tv:". */
const SETTINGS = { soundOutput: 'tv_speaker', eArcSupport: 'off', pictureMode: 'vivid', eyeComfortMode: 'on', soundMode: 'standard',
  backlight: 60, energySaving: 'auto', gameOptimization: 'off', hdrDynamicToneMapping: 'on' };
const VALUES = { pictureMode: ['vivid', 'tv:mode'], soundMode: ['standard', 'movie'], energySaving: ['auto', 'off', 'max'],
  gameOptimization: ['on', 'off'], hdrDynamicToneMapping: ['on', 'off', 'HGIG'] };
async function tv(uri, params) {
  if (uri.endsWith('/getAllInputStatus')) return { returnValue: true, arcDevice: true, devices: [{ id: 'HDMI_2', appId: 'com.webos.app.hdmi2', label: 'tv:HDMI 2', hdmiPlugIn: true }] };
  if (uri.endsWith('/listApps')) return { returnValue: true, apps: [{ id: 'com.webos.app.livetv' }] };
  if (uri.endsWith('connectionmanager/getStatus')) return { returnValue: true, wifi: { state: 'disconnected' }, wired: { state: 'connected' } };
  if (uri.endsWith('/getSystemSettingDesc')) {
    const key = params.keys[0];
    return { returnValue: true, results: [{ key, ui: { active: true }, values: VALUES[key] ?
      { arrayExt: VALUES[key].map((value) => ({ value, visible: true, active: true })) } : { range: { min: 0, max: 100, interval: 1 } } }] };
  }
  if (uri.endsWith('/getSystemSettings')) return { returnValue: true, settings: params.keys.reduce((o, k) => Object.assign(o, { [k]: SETTINGS[k] }), {}) };
  if (uri.endsWith('/timer/sleep/getRemainTime')) return { returnValue: true, sleepTimeMinute: 29, sleepTimeSecond: 30 };
  return { returnValue: true };
}

function fetchPage(url, form) {
  return new Promise((resolve, reject) => {
    const req = http.request(requestOptions(url, { method: form ? 'POST' : 'GET',
      headers: form ? { 'Content-Type': 'application/x-www-form-urlencoded', 'Content-Length': Buffer.byteLength(form) } : {} }), (res) => {
      let buf = '';
      res.on('data', (c) => { buf += c; });
      res.on('end', () => resolve(buf));
    });
    req.on('error', reject);
    req.end(form || undefined);
  });
}
/* a page's words, as a reader sees them */
const seen = (html) => html.replace(/<style>[\s\S]*?<\/style>/, '').replace(/<[^>]+>/g, '\n').replace(/&#39;/g, '\'').replace(/&amp;/g, '&')
  .split('\n').map((s) => s.trim()).filter(Boolean);

test('words: what the service sends to be shown is in the language in use, and in English again after', async (t) => {
  t.after(() => lang.use('en'));
  lang.use('en');
  const cfg = { controlCenter: ['power', 'screenOff', 'network', 'sleepTimer', 'inputs', 'sound', 'pictureMode', 'eyeComfort', 'soundMode',
    'brightness', 'energySaving', 'gameOptimizer', 'toneMapping', 'recents', 'accessibility', 'settings'].map((id) => ({ id, size: 'wide' })) };
  const control = createControl({ luna: tv, log: () => {}, readConfig: () => JSON.parse(JSON.stringify(cfg)), writeConfig: () => {} });
  const updates = createUpdates({ version: '0.27.0', readConfig: () => ({ updates: { automatic: true } }), writeConfig: () => {},
    fetchRelease: async () => ({ id: 'com.github.pbalazaar.homeplus', version: '0.28.0' }) });
  const stuck = createUpdates({ version: '0.27.0', readConfig: () => ({}), writeConfig: () => {},
    fetchRelease: async () => { throw lang.problem('Release check returned HTTP %d', 503); } });
  const settings = createSettings({ log: () => {}, readConfig: () => ({ prefs: { iconLook: 'tinted' } }), setPrefs: () => {},
    home: async () => ({ mode: 'watch', noFlashActive: false, noFlashAvailable: true, settingsKey: { available: true, on: true },
      inputKey: { available: true, on: false }, piccap: true, defaultHomeAvailable: false, defaultHomeReason: lang.tr('Home+ is not registered as a Home app') }),
    setHome: async () => {}, apps: async () => [{ id: 'io.strem.tv', title: 'tv:Stremio' }],
    tvApps: async () => [{ id: 'com.palm.app.settings', label: lang.tr('All Settings') }],
    accounts: () => ({ stremio: { connected: false }, trakt: { configured: false, connected: false }, jellyfin: { connected: false },
      plex: { connected: false }, emby: { connected: false }, tmdb: { configured: false } }),
    version: '0.27.0', elevated: () => true, updates });
  await updates.act({ action: 'check' });
  await stuck.act({ action: 'check' });
  await sleep(20);

  /* as the API sends them: a row's own functions stay behind */
  const all = async () => JSON.parse(JSON.stringify({ control: await control.state(), settings: await settings.state(), updates: updates.state(), stuck: stuck.state(),
    note: { value: `${createYouTube.playTime(3720)}  ·  ${createYouTube.age(2 * 3600 * 1000)}`, label: createYouTube.age(60000), title: createYouTube.age(0) },
    errors: { message: lang.shown(lang.problem('%s can\'t be deleted', 'tv:Netflix')), title: lang.shown(new Error('LG Input Hook isn\'t installed')),
      value: lang.shown(new Error('tv:ECONNREFUSED')) } }));

  const english = await all();
  assert.equal(english.updates.summary, 'Home+ 0.28.0 is in the Homebrew Channel.');
  assert.equal(english.stuck.message, 'Release check returned HTTP 503');
  assert.equal(english.note.value, '1 hr 2 min  ·  2 hours ago');
  assert.deepEqual([english.note.label, english.note.title], ['1 minute ago', 'Just now']);
  assert.equal(english.errors.message, 'tv:Netflix can\'t be deleted');
  assert.ok(words(english, 'english').every((w) => !/[‹›]/.test(w[1])), 'English has none of the language\'s marks');

  const made = everyText(t);
  assert.ok(made.count > 250, `${made.count} texts found in the service's sources`);
  assert.equal(lang.use('qps', made.dir), true);
  const other = await all();
  const said = words(other, 'answer'), plain = said.filter((w) => !/^‹[^]*›$/.test(w[1]) && !elsewhere(w[1]));
  assert.deepEqual(plain, [], 'words that were never looked up');
  assert.equal(said.length, words(english, 'answer').length, 'as many words as in English');
  assert.ok(said.filter((w) => /^‹/.test(w[1])).length > 150, `most of the ${said.length} words are Home+'s own`);
  assert.equal(other.updates.summary, '‹Home+ 0.28.0 is in the Homebrew Channel.›');
  assert.equal(other.stuck.message, '‹Release check returned HTTP 503›', 'a failed check\'s reason, said in the language when it\'s asked for');
  assert.equal(other.note.value, '‹1 hr 2 min›  ·  ‹2 hours ago›');
  assert.equal(other.errors.message, '‹tv:Netflix can\'t be deleted›');
  assert.equal(other.errors.title, '‹LG Input Hook isn\'t installed›', 'an error thrown with its English');
  assert.equal(other.errors.value, 'tv:ECONNREFUSED', 'a reason from elsewhere stays as it came');
  assert.equal(other.control.catalog.length, english.control.catalog.length);
  assert.ok(other.control.catalog.some((c) => c.group === 'Home+'), 'a group named for Home+ is a name');

  lang.use('en');
  const back = await all(), was = words(english, 'answer');
  assert.deepEqual(words(back, 'answer').filter((w, i) => w[1] !== was[i][1]), [], 'words kept from the other language');
  assert.deepEqual(back, english, 'English again, to the byte');
});

test('words: the phone\'s keys page is in the language in use, with nothing of a translation taken as markup', async (t) => {
  t.after(() => lang.use('en'));
  const was = process.env.HOMEPLUS_KEYS_HOST;
  process.env.HOMEPLUS_KEYS_HOST = '127.0.0.1';
  t.after(() => { if (was === undefined) delete process.env.HOMEPLUS_KEYS_HOST; else process.env.HOMEPLUS_KEYS_HOST = was; });
  const none = { status: () => ({ configured: false, serverUrl: '' }), setKey: async () => { throw lang.problem('TMDB didn\'t answer (%d)', 500); },
    setup: () => { throw new Error('YouTube needs the client’s secret too'); },
    setServer: () => { throw new Error('The server URL must start with http:// or https://'); } };
  const emby = { status: () => ({ connected: false }), suggest: async () => 'http://den:8096', signIn: async () => { throw lang.problem('Wrong user name or password'); } };
  const page = freshRequire('../service/keys')({ tmdb: none, trakt: none, youtube: none, jellyfin: none, emby, log: () => {}, emit: () => {} });
  t.after(() => page.close());
  const url = (await page.open()).url;

  lang.use('en');
  const english = seen(await fetchPage(url));
  assert.ok(english.indexOf('Make a free account at themoviedb.org, then under') >= 0 && english.indexOf('Settings → API') >= 0, english.join(' | '));

  const made = everyText(t);
  lang.use('qps', made.dir);
  const own = ['Home+', 'TMDB', 'Trakt', 'YouTube', 'Jellyfin', 'developer.trakt.tv/apps', 'http://localhost', 'http://192.168.1.10:8096'];
  const pieces = seen(await fetchPage(url));
  /* a sentence with a link in it comes in pieces: each starts a text, ends one, or is the link's own words */
  assert.deepEqual(pieces.filter((s) => own.indexOf(s) < 0 && !/^‹|›$/.test(s) && !/^(with|as its reply URI, then copy its Client ID\.›)/.test(s)), [], pieces.join(' | '));
  assert.ok(pieces.indexOf('‹Settings → API›') >= 0 && pieces.indexOf('‹Google Cloud console›') >= 0, 'a link\'s words are a text of their own');
  assert.ok(pieces.indexOf('‹Save›') >= 0 && pieces.indexOf('‹not set up›') >= 0);

  const saved = seen(await fetchPage(url, 'tmdbKey=x&youtubeClientId=y&jellyfinServer=bad'));
  assert.ok(saved.indexOf('TMDB: ‹TMDB didn\'t answer (500)›') >= 0, saved.join(' | '));
  assert.ok(saved.indexOf('YouTube: ‹YouTube needs the client’s secret too›.') >= 0, saved.join(' | '));
  assert.ok(saved.indexOf('Jellyfin: ‹The server URL must start with http:// or https://›.') >= 0, saved.join(' | '));

  await page.open('emby'); /* its sign-in, on the same page */
  const signIn = seen(await fetchPage(url));
  assert.ok(signIn.indexOf('‹Sign In to Emby›') >= 0 && signIn.indexOf('‹Password›') >= 0 && signIn.indexOf('‹Sign In›') >= 0, signIn.join(' | '));
  assert.deepEqual(signIn.filter((s) => own.indexOf(s) < 0 && !/^‹|›$/.test(s)), [], signIn.join(' | '));
  assert.ok(seen(await fetchPage(url, 'embyUser=x')).indexOf('‹Wrong user name or password›') >= 0);
  await page.open();

  /* a translation is somebody else's text: its markup is shown, not run */
  fs.writeFileSync(path.join(made.dir, 'zz.json'), JSON.stringify({ name: 'Markup', strings: {
    Save: '<script>alert(1)</script>',
    'Create an app at %s with %s as its reply URI, then copy its Client ID.': '<b>%2$s</b> & %1$s'
  } }));
  assert.equal(lang.use('zz', made.dir), true);
  const html = await fetchPage(url);
  assert.ok(html.indexOf('<script>alert(1)</script>') < 0 && html.indexOf('&lt;script&gt;alert(1)&lt;/script&gt;') >= 0);
  assert.ok(html.indexOf('&lt;b&gt;<code>http://localhost</code>&lt;/b&gt; &amp; <a href="https://developer.trakt.tv/apps">developer.trakt.tv/apps</a>') >= 0,
    'its placeholders take the page\'s own links, in the translation\'s order');
});
