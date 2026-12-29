/* The service's local HTTP API, end to end: the real service on the preview harness's
 * stand-in webOS (tools/native-preview/harness.js), with its mock Stremio library and TMDB.
 * It runs on its own port with its config in a temporary folder, so no root is needed. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const { mockServer, startService, sleep, until, jsonLines } = require('./helpers');

const ROOT = path.join(__dirname, '..');
let svc, dir;
const call = (...args) => svc.call(...args);
const within5s = (p) => Promise.race([p, new Promise((resolve, reject) => setTimeout(() => reject(new Error('still waiting after 5 s')), 5000))]);

test.before(async () => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-api-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix,youtube|YouTube,stremio|Stremio,com.github.pmiraka.homeplus|Home+'); /* (and the old Home+, not uninstalled yet) */
  for (let i = 0; i < 5; i++) fs.writeFileSync(path.join(dir, `show${i}.jpg`), `a picture of show ${i}`); /* the mock Stremio's */
  fs.mkdirSync(path.join(dir, 'lginputhook')); /* LG Input Hook, with the Home key bound to Home+ */
  fs.writeFileSync(path.join(dir, 'lginputhook', 'keybinds.json'), JSON.stringify({ 773: { action: 'launch', id: 'com.github.pbalazaar.homeplus' } }));
  svc = await startService(dir, {
    HOMEPLUS_PREVIEW_TMDB: '1',
    HOMEPLUS_PREVIEW_FOREGROUND: 'com.github.pbalazaar.homeplus', /* Home+ is in front */
    HOMEPLUS_INPUTHOOK_BINDS: path.join(dir, 'lginputhook', 'keybinds.json')
  });
});

test.after(async () => {
  if (svc) await svc.stop();
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('api: /api/status answers without the token (the launcher asks before it has one)', async () => {
  const r = await call('GET', '/api/status', { auth: false });
  assert.equal(r.status, 200);
  assert.equal(r.json.version, JSON.parse(fs.readFileSync(path.join(ROOT, 'native/appinfo.json'), 'utf8')).version);
  assert.equal(r.json.token, true, 'the token file was written');
  assert.equal(r.json.id, 'com.github.pbalazaar.homeplus.service', 'which service this is: the old Home+\'s answers on the same port');
  assert.equal(r.json.tmdbConfigured, true, 'the first status response lets the launcher load provider titles immediately');
});

test('api: the welcome steps: done once finished or skipped; an install that answered the Home question has had them', async () => {
  const onboarded = async () => (await call('GET', '/api/status', { auth: false })).json.onboarded;
  assert.equal(await onboarded(), true, 'Home+ before the welcome steps asked only about the Home button, and it was answered');
  await call('POST', '/api/home', { body: { onboarded: false } }); /* they start (as on a fresh install) */
  assert.equal(await onboarded(), false);
  const r = await call('POST', '/api/home', { body: { mode: 'watch', asked: true, onboarded: false } }); /* the Home step */
  assert.equal(r.json.mode, 'watch');
  assert.equal(await onboarded(), false, 'answering the Home question halfway through isn\'t finishing');
  await call('POST', '/api/home', { body: { onboarded: true } });
  assert.equal(await onboarded(), true);
  assert.equal(JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8')).onboarded, true, 'kept in config.json');
});

test('api: Live TV missing from listApps needs confirmation from getAppInfo', async (t) => {
  const tv = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-tuner-'));
  t.after(() => fs.rmSync(tv, { recursive: true, force: true, maxRetries: 5 }));
  fs.writeFileSync(path.join(tv, 'apps.txt'), 'netflix|Netflix');
  const id = 'com.webos.app.livetv';
  for (const found of [false, true]) {
    const log = path.join(tv, String(found) + '.log');
    const service = await startService(tv, {
      HOMEPLUS_PREVIEW_LUNA_LOG: log,
      HOMEPLUS_PREVIEW_UNLISTED_LIVE_TV: '1',
      HOMEPLUS_PREVIEW_APP_VERSIONS: JSON.stringify(found ? { [id]: '1.0' } : {})
    });
    try {
      await service.call('POST', '/api/prefs', { body: { inputsRow: true } });
      const { apps } = (await service.call('GET', '/api/apps')).json;
      const { inputs } = (await service.call('GET', '/api/control')).json;
      assert.equal(apps.some((app) => app.id === id && app.input), found);
      assert.equal(inputs.some((input) => input.appId === id), found);
      if (found) {
        const opened = await service.call('POST', '/api/control', { body: { action: 'input', value: id } });
        assert.equal(opened.status, 200);
      }
      const calls = fs.readFileSync(log, 'utf8').trim().split('\n').map((line) => JSON.parse(line));
      assert.equal(calls.filter((c) => c.uri.endsWith('/getAppInfo') && c.params?.id === id).length, 1);
    } finally { await service.stop(); }
  }
});

test('api: Live TV is found once webOS answers, after a lookup that timed out', async (t) => {
  const tv = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-tuner-'));
  t.after(() => fs.rmSync(tv, { recursive: true, force: true, maxRetries: 5 }));
  fs.writeFileSync(path.join(tv, 'apps.txt'), 'netflix|Netflix');
  const id = 'com.webos.app.livetv', log = path.join(tv, 'luna.log');
  const service = await startService(tv, {
    HOMEPLUS_PREVIEW_LUNA_LOG: log,
    HOMEPLUS_PREVIEW_LUNA_SILENT: '/getAppInfo$',
    HOMEPLUS_PREVIEW_LUNA_SILENT_TIMES: '1',
    HOMEPLUS_PREVIEW_UNLISTED_LIVE_TV: '1',
    HOMEPLUS_PREVIEW_APP_VERSIONS: JSON.stringify({ [id]: '1.0' })
  });
  t.after(() => service.stop());
  const inRow = async () => (await service.call('GET', '/api/apps')).json.apps.some((app) => app.id === id && app.input);
  const inControl = async () => (await service.call('GET', '/api/control')).json.inputs.some((input) => input.appId === id);
  const lookups = () => jsonLines(log).filter((c) => c.uri.endsWith('/getAppInfo') && c.params?.id === id).length;
  await service.call('POST', '/api/prefs', { body: { inputsRow: true } });
  assert.deepEqual(await Promise.all([inRow(), inControl()]), [false, false], 'webOS says nothing: not shown');
  assert.equal(lookups(), 1, 'one lookup for both');
  assert.equal(await inControl(), true, 'asked again, and there');
  assert.equal(await inRow(), true);
  assert.equal(lookups(), 2, 'and the answer is kept');
});

test('api: everything else needs the token', async () => {
  assert.equal((await call('GET', '/api/apps', { auth: false })).status, 403);
  assert.equal((await call('GET', '/api/apps', { headers: { 'X-Homeplus-Token': 'wrong' } })).status, 403);
  /* the inputs' row off (the default): the list is as it was before the row, no inputs in it */
  const off = await call('GET', '/api/apps');
  assert.equal(off.status, 200);
  assert.deepEqual(off.json.apps.filter((a) => a.input), [], 'the row off: no inputs, so the home screen is as before');
  assert.equal((await call('POST', '/api/prefs', { body: { inputsRow: true } })).status, 200);
  const r = await call('GET', '/api/apps');
  await call('POST', '/api/prefs', { body: { inputsRow: false } });
  assert.equal(r.status, 200);
  const apps = r.json.apps.filter((a) => !a.input), inputs = r.json.apps.filter((a) => a.input);
  assert.deepEqual(apps.map((a) => a.id).sort(), ['netflix', 'stremio', 'youtube']);
  /* the inputs with something plugged in, first, for the row above the apps (the stand-in TV has HDMI 2 in use, and
   * an AV receiver on HDMI 3 with a player behind it: a capsule of its own, after the receiver's) */
  assert.deepEqual(inputs.map((a) => a.id), ['com.webos.app.livetv', 'com.webos.app.hdmi2', 'com.webos.app.hdmi3', 'com.webos.app.hdmi3#11#2300']);
  assert.deepEqual(inputs.slice(2).map((a) => a.title), ['Receiver', 'Blu-ray'], 'the receiver by its own name, the player by its own');
  assert.equal(inputs[3].listed, false);
  assert.equal(inputs[3].place, -1);
  assert.equal(r.json.apps[0].id, 'com.webos.app.livetv');
  assert.equal(inputs[1].removable, false);
  assert.equal(inputs[1].title, 'PS5', 'one name: what\'s plugged in, not the port\'s with it');
  assert.equal(inputs[1].device, '');
  assert.equal(inputs[0].listed, false, 'Live TV is no app to show: no tile while the row is off');
});

test('api: web pages and other hosts are turned away, even with the token', async () => {
  assert.equal((await call('GET', '/api/apps', { headers: { Origin: 'http://example.com' } })).status, 403);
  assert.equal((await call('GET', '/api/status', { auth: false, headers: { Origin: 'http://example.com' } })).status, 403);
  assert.equal((await call('GET', '/api/apps', { headers: { Host: 'evil.example.com' } })).status, 403, 'DNS rebinding');
  assert.equal((await call('GET', '/api/status', { auth: false, headers: { Host: 'evil.example.com' } })).status, 403, 'DNS rebinding on /api/status');
  assert.equal((await call('POST', '/api/restart', { auth: false, headers: { Host: 'evil.example.com' } })).status, 403, 'DNS rebinding on /api/restart');
});

test('api: Continue Watching from Stremio, with every account\'s state for Settings', async () => {
  const r = await call('GET', '/api/continue');
  assert.equal(r.status, 200);
  assert.equal(r.json.source, 'stremio');
  assert.ok(r.json.items.length > 0);
  assert.ok(r.json.items.every((it) => it.source === 'stremio' && it.name));
  assert.ok(r.json.items.every((it) => !it.background || it.background.startsWith('/img/')), 'pictures go through the service');
  assert.ok(r.json.items.every((it) => it.genre && it.year && it.rating && it.overview), 'Stremio titles include TMDB details');
  assert.equal(r.json.tmdb.configured, true);
  assert.equal(typeof r.json.jellyfin.connected, 'boolean');
  assert.equal(typeof r.json.plex.connected, 'boolean');
  assert.equal(typeof r.json.emby.connected, 'boolean');
});

test('api: Top Shelf detail preference keeps the original Stremio list when off', async () => {
  try {
    const off = await call('POST', '/api/prefs', { body: { topShelfDetails: 'off' } });
    assert.equal(off.json.topShelfDetails, 'off');
    const plain = (await call('GET', '/api/continue')).json.items.filter((it) => it.source === 'stremio');
    assert.ok(plain.length > 0);
    assert.ok(plain.every((it) => !it.genre && !it.rating && !it.overview));

    const compact = await call('POST', '/api/prefs', { body: { topShelfDetails: 'compact' } });
    assert.equal(compact.json.topShelfDetails, 'compact');
    const enriched = (await call('GET', '/api/continue')).json.items.filter((it) => it.source === 'stremio');
    assert.ok(enriched.every((it) => it.genre && it.rating && it.overview));
  } finally {
    await call('POST', '/api/prefs', { body: { topShelfDetails: 'full' } });
  }
  assert.equal((await call('GET', '/api/prefs')).json.topShelfDetails, 'full');
});

test('api: what\'s popular on a streaming app, and what\'s trending for an app with no picture', async () => {
  const netflix = await call('GET', '/api/featured?app=netflix');
  assert.equal(netflix.json.kind, 'popular');
  assert.equal(netflix.json.provider, 'Netflix');
  assert.ok(netflix.json.items.length >= 3);
  assert.ok(netflix.json.items.every((it) => it.background.startsWith('/img/')));
  assert.equal((await call('GET', '/api/featured?app=youtube')).json.kind, 'trending');
  assert.equal((await call('GET', '/api/featured?app=nothing.installed')).json.items.length, 0);
});

test('api: an HDMI input webOS lists as an app says where in the list it is, for the launcher to keep it there', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-input-place-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix,com.webos.app.hdmi2|HDMI 2,youtube|YouTube');
  const s = await startService(d);
  try {
    const ids = (await s.call('GET', '/api/apps')).json.apps.map((a) => a.id); /* the row off: as webOS lists them */
    await s.call('POST', '/api/prefs', { body: { inputsRow: true } });
    const apps = (await s.call('GET', '/api/apps')).json.apps, hdmi = apps.filter((a) => a.id === 'com.webos.app.hdmi2');
    assert.equal(hdmi.length, 1);
    assert.ok(hdmi[0].input && hdmi[0].listed);
    assert.ok(ids.includes('com.webos.app.hdmi2'));
    assert.equal(hdmi[0].place, ids.indexOf('com.webos.app.hdmi2'));
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('api: the launcher opens a player behind an AV receiver by the id the Control Center gives it', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-input-behind-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const log = path.join(d, 'luna.log');
  const s = await startService(d, { HOMEPLUS_PREVIEW_LUNA_LOG: log });
  try {
    const player = (await s.call('GET', '/api/control')).json.inputs.find((i) => i.label === 'Blu-ray');
    assert.equal((await s.call('POST', '/api/launch', { body: { id: player.appId } })).json.returnValue, true);
    const launches = jsonLines(log)
      .filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params);
    assert.deepEqual(launches, [{ id: 'com.webos.app.hdmi3', params: { id: 'uniqueId', value: '11', PhysicalAddress: '2300' } }]);
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('api: recommendation launches open the title without a search hint, or fall back to the app with its hint', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-recommendation-api-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const log = path.join(d, 'luna.log');
  const s = await startService(d, { HOMEPLUS_PREVIEW_RECOMMENDATIONS: '1', HOMEPLUS_PREVIEW_LUNA_LOG: log });
  const lines = () => jsonLines(log);
  const launches = () => lines().filter((l) => l.uri === 'luna://com.webos.applicationManager/launch');
  const toasts = () => lines().filter((l) => l.uri.endsWith('/createToast'));
  try {
    const shelf = (await s.call('GET', '/api/featured?app=netflix')).json;
    assert.equal(shelf.kind, 'recommendations');
    const direct = await s.call('POST', '/api/launch', { body: {
      id: 'netflix', recommendationId: shelf.items[0].id, toast: 'Search for Northern Lights'
    } });
    assert.equal(direct.json.returnValue, true);
    assert.deepEqual(launches().map((l) => l.params), [{
      id: 'netflix', replaceParams: { deeplinkingParams: { target: '$CONTENTID', value: 'preview-title-0' } }
    }]);
    await sleep(1800);
    assert.equal(toasts().length, 0, 'a successful title launch needs no search hint');

    const fallback = await s.call('POST', '/api/launch', { body: {
      id: 'netflix', recommendationId: 'rec:invalid', params: { fallback: true }, toast: 'Search for the title'
    } });
    assert.equal(fallback.json.returnValue, true);
    assert.deepEqual(launches().map((l) => l.params), [
      { id: 'netflix', replaceParams: { deeplinkingParams: { target: '$CONTENTID', value: 'preview-title-0' } } },
      { id: 'netflix', params: { fallback: true } }
    ]);
    await until(() => toasts().length, 5000, 'the fallback search hint');
    assert.deepEqual(toasts().map((l) => l.params.message), ['Search for the title']);
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('api: an app\'s own recommendations the owner hid give way to what\'s popular on it, and come back', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-recommendations-hidden-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const s = await startService(d, { HOMEPLUS_PREVIEW_RECOMMENDATIONS: '1', HOMEPLUS_PREVIEW_TMDB: '1' });
  try {
    assert.equal((await s.call('GET', '/api/featured?app=netflix')).json.kind, 'recommendations');
    const hid = await s.call('POST', '/api/prefs', { body: { hiddenRecommendations: ['netflix'] } });
    assert.deepEqual(hid.json.hiddenRecommendations, ['netflix'], 'the launcher keeps the saved list');
    const popular = (await s.call('GET', '/api/featured?app=netflix')).json;
    assert.equal(popular.kind, 'popular');
    assert.equal(popular.provider, 'Netflix');
    assert.ok(popular.items.length >= 3);
    await s.call('POST', '/api/prefs', { body: { hiddenRecommendations: [] } });
    assert.equal((await s.call('GET', '/api/featured?app=netflix')).json.kind, 'recommendations');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('api: a title\'s picture comes through the service, and is kept for next time', async () => {
  const pic = (await call('GET', '/api/continue')).json.items.find((it) => it.background).background;
  const get = () => new Promise((resolve, reject) => {
    http.get({ host: '127.0.0.1', port: svc.port, path: pic, headers: { 'X-Homeplus-Token': svc.token } }, (res) => {
      let body = '';
      res.on('data', (c) => { body += c; });
      res.on('end', () => resolve({ status: res.statusCode, body }));
    }).on('error', reject);
  });
  const first = await get();
  assert.equal(first.status, 200);
  assert.match(first.body, /^a picture of show \d$/);
  const kept = path.join(dir, 'config', 'images', pic.slice('/img/'.length));
  await until(() => fs.existsSync(kept), 5000, 'the picture to be kept');
  assert.equal(fs.readFileSync(kept, 'utf8'), first.body);
  assert.deepEqual(await get(), first);
});

test('api: Recents lists the apps you opened that still run, and a closed one stays out', async () => {
  /* the stand-in TV runs Netflix, YouTube, Spotify and Disney+; YouTube, then Netflix, then
   * Spotify were opened (Spotify isn't on this home screen); Disney+ never was */
  const ids = async () => (await call('GET', '/api/running')).json.apps.map((a) => a.id);
  assert.deepEqual(await ids(), ['youtube', 'netflix']);
  assert.equal((await call('POST', '/api/close', { body: { id: 'youtube' } })).status, 200);
  assert.deepEqual(await ids(), ['netflix'], 'webOS still runs YouTube (it may start it again), but you closed it');
});

test('api: the Control Center reads the TV and changes it', async () => {
  const st = await call('GET', '/api/control');
  assert.equal(st.status, 200);
  assert.deepEqual(st.json.network, { kind: 'wifi', name: 'Home Wi-Fi' });
  assert.ok(st.json.inputs.some((i) => i.device === 'PS5'));
  const before = st.json.sleepTimer;
  const after = await call('POST', '/api/control', { body: { action: 'sleepTimer', value: 'next' } });
  assert.equal(after.status, 200);
  assert.notEqual(after.json.sleepTimer, before);
  const bad = await call('POST', '/api/control', { body: { action: 'sleepTimer', value: '45' } });
  assert.ok(bad.status >= 400, 'a value LG doesn\'t have is refused');
  assert.match(bad.json.errorText, /sleep timer/);
  assert.equal((await call('GET', '/api/control')).json.sleepTimer, after.json.sleepTimer, 'and nothing changed');
});

test('api: on webOS 4.0 the Control Center has no Sleep Timer, and an older service turns the screen off', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-webos4-')), log = path.join(d, 'luna.log');
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const s = await startService(d, { HOMEPLUS_PREVIEW_WEBOS4: '1', HOMEPLUS_PREVIEW_LUNA_LOG: log });
  try {
    const st = (await s.call('GET', '/api/control')).json;
    const there = (id) => st.catalog.find((c) => c.id === id).available;
    assert.deepEqual([there('sleepTimer'), there('screenOff'), there('brightness')], [false, true, true]);
    assert.equal((await s.call('POST', '/api/control', { body: { action: 'screenOff' } })).status, 200);
    const asked = jsonLines(log).filter((c) => c.uri.endsWith('/turnOffScreen'));
    assert.deepEqual(asked.map((c) => [c.uri, c.params]), [
      ['luna://com.webos.service.tvpower/power/turnOffScreen', { standbyMode: 'active' }],
      ['luna://com.webos.service.tv.power/turnOffScreen', { standbyMode: 'active' }]
    ]);
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('api: preferences are kept in the config file', async () => {
  await call('POST', '/api/prefs', { body: { clock24: true } });
  assert.equal((await call('GET', '/api/prefs')).json.clock24, true);
  const cfg = JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8'));
  assert.equal(cfg.prefs.clock24, true);
});

test('api: sign-ins change things, so they take POST only', async () => {
  assert.equal((await call('GET', '/api/stremio/link')).status, 405);
  assert.equal((await call('GET', '/api/stremio/status')).status, 200);
});

test('api: the Settings key binds through LG Input Hook, and only Home+\'s bind comes and goes', async () => {
  const binds = () => JSON.parse(fs.readFileSync(path.join(dir, 'lginputhook', 'keybinds.json'), 'utf8'));
  const home = binds()[773];
  assert.deepEqual((await call('GET', '/api/home')).json.settingsKey, { available: true, on: false });
  const on = await call('POST', '/api/home', { body: { settingsKey: true } });
  assert.deepEqual(on.json.settingsKey, { available: true, on: true });
  assert.equal(binds()[139].action, 'exec');
  const script = path.join(dir, 'lginputhook', 'homeplus-settings.sh'); /* a plain command: LG Input Hook runs it without a shell */
  assert.equal(binds()[139].command, `sh ${script}`);
  assert.match(fs.readFileSync(script, 'utf8'), /homeplus-key settings .*\n.*com\.webos\.app\.quicksettings/, 'LG\'s Quick Settings once Home+ is gone');
  assert.deepEqual(binds()[773], home, 'the Home key\'s bind stays');
  await call('POST', '/api/home', { body: { settingsKey: false } });
  assert.equal(binds()[139], undefined);
  assert.deepEqual(binds()[773], home);
});

test('api: the Input key binds through LG Input Hook too, beside the Settings key\'s', async () => {
  const binds = () => JSON.parse(fs.readFileSync(path.join(dir, 'lginputhook', 'keybinds.json'), 'utf8'));
  const home = binds()[773];
  assert.deepEqual((await call('GET', '/api/home')).json.inputKey, { available: true, on: false });
  await call('POST', '/api/home', { body: { settingsKey: true } });
  const on = await call('POST', '/api/home', { body: { inputKey: true } });
  assert.deepEqual(on.json.inputKey, { available: true, on: true });
  const script = path.join(dir, 'lginputhook', 'homeplus-input.sh'); /* a plain command: LG Input Hook runs it without a shell */
  assert.deepEqual(binds()[241], { action: 'exec', command: `sh ${script}` });
  assert.match(fs.readFileSync(script, 'utf8'), /homeplus-key input .*\n.*com\.webos\.app\.quickinputpicker/, 'LG\'s Input picker once Home+ is gone');
  assert.equal(binds()[139].command, `sh ${path.join(dir, 'lginputhook', 'homeplus-settings.sh')}`, 'the Settings key\'s stays');
  await call('POST', '/api/home', { body: { inputKey: false } });
  assert.equal(binds()[241], undefined);
  assert.equal(binds()[139].action, 'exec', 'and still does');
  await call('POST', '/api/home', { body: { settingsKey: false } });
  assert.deepEqual(binds()[773], home);
});

test('api: the Input key, with Home+ in front, reaches the launcher as an event', async () => {
  const waiting = call('GET', '/api/events');
  await new Promise((resolve) => setTimeout(resolve, 100));
  assert.deepEqual((await call('POST', '/api/key', { body: { key: 'input' } })).json, { opened: 'controlCenter' });
  assert.deepEqual((await waiting).json, { events: ['inputs'] });
});

test('api: the Settings key, with Home+ in front, reaches the launcher as an event', async () => {
  const waiting = call('GET', '/api/events'); /* the launcher's request, answered when something happens */
  await new Promise((resolve) => setTimeout(resolve, 100));
  assert.deepEqual((await call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'controlCenter' });
  assert.deepEqual((await waiting).json, { events: ['controlCenter'] });
  assert.ok((await call('POST', '/api/key', { body: { key: 'volumeUp' } })).status >= 400, 'only keys Home+ handles');
});

test('api: an app can be deleted from the TV, but not Home+ itself or what roots the TV', async () => {
  const apps = (await call('GET', '/api/apps')).json.apps;
  assert.equal(apps.find((a) => a.id === 'youtube').removable, true);
  assert.deepEqual((await call('POST', '/api/remove', { body: { id: 'youtube' } })).json, { returnValue: true, deleted: 'youtube' });
  const self = await call('POST', '/api/remove', { body: { id: 'com.github.pbalazaar.homeplus' } });
  assert.ok(self.status >= 400);
  assert.match(self.json.errorText, /can't be deleted/);
  assert.ok((await call('POST', '/api/remove', { body: { id: 'not.installed' } })).status >= 400);
});

test('api: a TV service that never answers doesn\'t keep a request waiting', async () => {
  /* a second service, on a TV whose app list and network state never come (a luna call gives up
   * after 15 s on the TV; here, after 500 ms) */
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-api-silent-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const s = await startService(d, { HOMEPLUS_PREVIEW_LUNA_SILENT: 'listApps|connectionmanager', HOMEPLUS_LUNA_TIMEOUT_MS: '500' });
  try {
    const apps = await within5s(s.call('GET', '/api/apps'));
    assert.ok(apps.status >= 500, `no app list is an error, not an empty list: ${apps.status}`);
    assert.match(apps.json.errorText, /didn't list its apps/);
    const cc = await within5s(s.call('GET', '/api/control'));
    assert.equal(cc.status, 200, 'the Control Center still opens, with what did answer');
    assert.equal(cc.json.network.kind, 'none');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('api: a server that hangs up halfway through its reply doesn\'t keep Continue Watching waiting', async () => {
  /* a second service, whose Stremio, Trakt and Jellyfin all hang up halfway through every reply */
  const cut = await mockServer(() => ({ cut: '{"result": [' }));
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-api-cut-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'stremio|Stremio');
  const s = await startService(d, { HOMEPLUS_PREVIEW_HTTPS: cut.base }); /* Stremio's and Trakt's APIs */
  try {
    const file = path.join(d, 'config', 'config.json');
    fs.writeFileSync(file, JSON.stringify(Object.assign(JSON.parse(fs.readFileSync(file, 'utf8')), {
      traktClientId: 'id', traktAccess: 'token', traktExpires: Date.now() + 86400000,
      jellyfin: { url: cut.base, userId: 'u1', user: 'Ann', token: 'token' }
    })));
    for (const p of ['/api/continue', '/api/continue?source=jellyfin']) {
      const r = await within5s(s.call('GET', p));
      assert.equal(r.status, 200, p);
      assert.deepEqual(r.json.items, [], p);
    }
    for (const p of ['/api/datastoreGet', '/sync/playback', '/UserItems/Resume']) assert.ok(cut.hits.some((h) => h.path === p), `asked for ${p}`);
  } finally {
    await s.stop();
    await cut.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('api: the Control Center\'s list and gallery, saved, stepped and reset', async () => {
  const st = (await call('GET', '/api/control')).json;
  assert.equal(st.controls.length, 11, 'the default list');
  assert.equal(st.controls[0].id, 'power');
  assert.ok(st.catalog.find((e) => e.id === 'soundMode').available);
  assert.equal(st.catalog.find((e) => e.id === 'ambientLight').available, false, 'no HyperHDR on the stand-in TV');
  const saved = await call('POST', '/api/control', { body: { action: 'layout', controls: [{ id: 'soundMode', size: 'wide' }, { id: 'power', size: 'small' }] } });
  assert.deepEqual(saved.json.controls.map((c) => `${c.id}:${c.size}:${c.value}`), ['soundMode:wide:Cinema', 'power:small:', 'settings:small:']);
  const ran = await call('POST', '/api/control', { body: { action: 'run', value: 'soundMode' } });
  assert.equal(ran.json.controls[0].value, 'Clear Voice', 'the next sound mode');
  const reset = await call('POST', '/api/control', { body: { action: 'reset' } });
  assert.equal(reset.json.controls.length, 11);
  assert.ok((await call('POST', '/api/control', { body: { action: 'run', value: 'nothing' } })).status >= 400);
});

test('api: disabling Home removes only Home+ hook bindings and can be repeated', async () => {
  const file = path.join(dir, 'lginputhook', 'keybinds.json');
  const others = { 139: { action: 'exec', command: `sh ${path.join(dir, 'lginputhook', 'homeplus-settings.sh')}` },
    241: { action: 'launch', id: 'someone.input' }, 42: { action: 'launch', id: 'someone.else' } };
  for (const home of [{ action: 'launch', id: 'com.github.pbalazaar.homeplus' },
    { action: 'exec', command: `sh ${path.join(dir, 'lginputhook', 'homeplus-home.sh')}` }]) {
    fs.writeFileSync(file, JSON.stringify({ ...others, 773: home }));
    assert.equal((await call('POST', '/api/home', { body: { mode: 'off' } })).status, 200);
    assert.deepEqual(JSON.parse(fs.readFileSync(file, 'utf8')), others);
    assert.equal((await call('POST', '/api/home', { body: { mode: 'off' } })).status, 200);
    assert.equal((await call('POST', '/api/home', { body: { mode: 'watch' } })).json.mode, 'watch');
  }
  fs.writeFileSync(file, JSON.stringify({ ...others, 773: { action: 'launch', id: 'someone.home' } }));
  await call('POST', '/api/home', { body: { mode: 'off' } });
  assert.equal(JSON.parse(fs.readFileSync(file, 'utf8'))[773].id, 'someone.home');
});

test('api: invalid hook file refuses disabling without overwriting it', async () => {
  const file = path.join(dir, 'lginputhook', 'keybinds.json');
  await call('POST', '/api/home', { body: { mode: 'watch' } });
  fs.writeFileSync(file, '{invalid');
  const r = await call('POST', '/api/home', { body: { mode: 'off' } });
  assert.equal(r.status, 500);
  assert.match(r.json.errorText, /keybinds/);
  assert.equal(fs.readFileSync(file, 'utf8'), '{invalid');
  assert.equal((await call('GET', '/api/home')).json.mode, 'watch');
  fs.writeFileSync(file, '{}');
});

test('api: choosing LG default Home removes the Home+ binding but preserves startup', async () => {
  const file = path.join(dir, 'lginputhook', 'keybinds.json');
  const other = { action: 'launch', id: 'someone.input' };
  fs.writeFileSync(file, JSON.stringify({ 773: { action: 'launch', id: 'com.github.pbalazaar.homeplus' }, 241: other }));
  assert.equal((await call('POST', '/api/home', { body: { startupEnabled: true } })).status, 200);
  const r = await call('POST', '/api/home', { body: { defaultHome: false } });
  assert.equal(r.status, 200, JSON.stringify(r.json));
  assert.equal(r.json.mode, 'off');
  assert.equal(r.json.startupEnabled, true);
  assert.deepEqual(JSON.parse(fs.readFileSync(file, 'utf8')), { 241: other });
});

test('api: persisted key-token works immediately at startup and readBody preserves split UTF-8 chunks', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-api-keytok-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  fs.mkdirSync(path.join(d, 'config'), { recursive: true });
  const keyTok = '0123456789abcdef0123456789abcdef0123456789abcdef';
  fs.writeFileSync(path.join(d, 'config', 'key-token'), keyTok);
  const s = await startService(d, {
    HOMEPLUS_PREVIEW_FOREGROUND: 'com.github.pbalazaar.homeplus'
  });
  try {
    // Immediate POST /api/key using persisted key-token before the 1.5s homeModeTimer fires
    const r = await s.call('POST', '/api/key', { auth: false, headers: { 'X-Homeplus-Token': keyTok }, body: { key: 'settings' } });
    assert.equal(r.status, 200);
    assert.deepEqual(r.json, { opened: 'controlCenter' });

    // Multi-byte UTF-8 character ("é" = 0xc3 0xa9) split across TCP chunks in POST /api/log
    const payload = Buffer.from(JSON.stringify({ message: 'café' }), 'utf8');
    const splitAt = payload.indexOf(0xc3) + 1;
    const status = await new Promise((resolve, reject) => {
      const req = http.request({
        host: '127.0.0.1', port: s.port, path: '/api/log', method: 'POST',
        headers: { 'X-Homeplus-Token': s.token, 'Content-Type': 'application/json', 'Content-Length': payload.length }
      }, (res) => { res.resume(); res.on('end', () => resolve(res.statusCode)); });
      req.on('error', reject);
      req.write(payload.slice(0, splitAt));
      setTimeout(() => req.end(payload.slice(splitAt)), 20);
    });
    assert.equal(status, 200);
    await until(() => fs.readFileSync(path.join(d, 'service.log'), 'utf8').includes('native: café'), 2000, 'UTF-8 log line');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});
