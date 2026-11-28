/* LG's Quick Settings and Input picker opening by themselves as the compositor rebuilds its key filters
 * (service/reload-guard.js): the guard against a stand-in for LG's systemUIManager; then the real service on
 * the preview harness's stand-in TV, whose configd has the C3's list and no LG Input Hook. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { EventEmitter } = require('events');
const createReloadGuard = require('../service/reload-guard');
const { KEY_FILTERS } = require('../service/keyfilter');
const { rmSync } = require('../service/remove'); /* (runtime.test.js runs this file on the TV's Node too) */
const { startService, until, last } = require('./helpers');

const { QUICK_SETTINGS, INPUT_PICKER, WATCH_MS } = createReloadGuard;
const OVERLAY = 'com.github.pbalazaar.homeplus.cc';
const tick = () => new Promise((resolve) => setImmediate(resolve));

/* LG's systemUIManager: show(ids) says which system UIs are on screen, as it does each time that changes */
function stubSysui({ refuse = false } = {}) {
  const subs = [], closed = [];
  return {
    closed,
    show: (ids) => subs.forEach((s) => s.emit('response', { payload: { returnValue: true, foregroundAppInfo: ids.map((appId) => ({ appId })) } })),
    luna: async (uri, params) => {
      assert.equal(uri, 'luna://com.webos.service.systemUIManager/closeByAppId');
      closed.push(params.appId);
      return { returnValue: true };
    },
    subscribe: (uri, params) => {
      assert.equal(uri, 'luna://com.webos.service.systemUIManager/getForegroundAppInfo');
      assert.deepEqual(params, { subscribe: true });
      const s = new EventEmitter();
      subs.push(s);
      if (refuse) setImmediate(() => s.emit('response', { payload: { returnValue: false, errorText: 'Unknown method "getForegroundAppInfo"' } }));
      return s;
    }
  };
}

function guard(sysui, clock) {
  const logged = [];
  const g = createReloadGuard({ luna: sysui.luna, subscribe: sysui.subscribe, log: (...p) => logged.push(p.join(' ')), now: () => clock.t });
  g.start();
  return Object.assign(g, { logged });
}

test('reload guard: Quick Settings or the Input picker on screen by themselves after a rebuild are closed, once a rebuild', async () => {
  const sysui = stubSysui(), clock = { t: 1000 };
  const g = guard(sysui, clock);
  sysui.show([]);
  g.rebuilt('Home+ changed the list');
  clock.t = 1412;
  sysui.show([QUICK_SETTINGS]);
  await tick();
  assert.deepEqual(sysui.closed, [QUICK_SETTINGS]);
  assert.match(g.logged.join('\n'), /LG's Quick Settings came on screen by itself 412 ms after Home\+ changed the list; closing it/);
  sysui.show([]);
  clock.t = 3000;
  sysui.show([QUICK_SETTINGS]);
  await tick();
  assert.deepEqual(sysui.closed, [QUICK_SETTINGS], 'once: the next is the owner\'s');
  sysui.show([]);
  sysui.show([INPUT_PICKER]);
  await tick();
  assert.deepEqual(sysui.closed, [QUICK_SETTINGS, INPUT_PICKER], 'the Input picker has its own');
  g.rebuilt('the list changed');
  sysui.show([]);
  clock.t += 300;
  sysui.show([QUICK_SETTINGS]);
  await tick();
  assert.deepEqual(sysui.closed, [QUICK_SETTINGS, INPUT_PICKER, QUICK_SETTINGS], 'a new rebuild, again');
});

test('reload guard: one asked for, one there already, Home+\'s own and one long after a rebuild stay', async () => {
  const sysui = stubSysui(), clock = { t: 5000 };
  const g = guard(sysui, clock);
  g.rebuilt('Home+ changed the list');
  sysui.show([INPUT_PICKER]); /* (the first answer: there before Home+ watched) */
  clock.t += 200;
  sysui.show([INPUT_PICKER, OVERLAY]);
  g.asked(QUICK_SETTINGS); /* (its key, through Home+) */
  clock.t += 2500;
  sysui.show([INPUT_PICKER, OVERLAY, QUICK_SETTINGS]);
  await tick();
  assert.deepEqual(sysui.closed, []);

  g.rebuilt('the list changed');
  sysui.show([]);
  clock.t += WATCH_MS;
  sysui.show([QUICK_SETTINGS, INPUT_PICKER]);
  await tick();
  assert.deepEqual(sysui.closed, [], 'long after it');
  assert.deepEqual(g.logged, []);
});

test('reload guard: a TV that can\'t say what\'s on screen says so once', async () => {
  const sysui = stubSysui({ refuse: true }), clock = { t: 0 };
  const g = guard(sysui, clock);
  await tick();
  g.rebuilt('Home+ changed the list');
  assert.deepEqual(sysui.closed, []);
  assert.match(g.logged.join('\n'), /can't watch them: Unknown method "getForegroundAppInfo"/);
  assert.equal(g.logged.length, 1);
});

/* the C3's list (webOS 23, configd's base layer), as getConfigs gave it on 2026-10-29 (keyfilter.test.js's) */
const KF = '/usr/lib/qt5/qml/KeyFilters/';
const LG_LIST = [
  ['preProcess', 'handleKeyBlockByApp'], ['systemUi', 'handleScreenSaver'], ['appLaunch', 'handleHotelmode'],
  ['appLaunch', 'handleAccessibility'], ['appLaunch', 'handleAvReset'], ['appLaunch', 'handleFreeSyncInfo'],
  ['appLaunch', 'handleFactoryReset'], ['appLaunch', 'handlePanelUTTUsbDownload'], ['appLaunch', 'handleExternalVendorOverlays'],
  ['appLaunch', 'handleLowSpeedDataBroadcast'], ['systemUi', 'handleGamepadKeys'], ['systemUi', 'handleSystemKeys'],
  ['appLaunch', 'handleHotkeys'], ['appLaunch', 'handleCPHotkeys'], ['appLaunch', 'handleFactoryKeys'],
  ['appLaunch', 'handleTvhotkeyAppLaunch'], ['appLaunch', 'handleLocalKeys'], ['systemUi', 'handleMagicNumber']
].map(([file, handler]) => ({ handler, file: `${KF}${file}.js` }));

/* The service with Settings' Settings Button on, on a TV without LG Input Hook: its filter goes in as it starts */
async function startTV(dir, lunaLog, list, onScreen, port) {
  return startService(dir, Object.assign(port ? { HOMEPLUS_PORT: String(port) } : {}, {
    HOMEPLUS_INPUTHOOK_BINDS: path.join(dir, 'no-lginputhook', 'keybinds.json'),
    HOMEPLUS_APP_DIR: path.join(dir, 'app'), HOMEPLUS_INITD_DIR: path.join(dir, 'init.d'),
    HOMEPLUS_PREVIEW_LUNA_LOG: lunaLog, HOMEPLUS_PREVIEW_KEEP_CONFIG: '1',
    HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({
      getConfigs: [[100, { returnValue: true, subscribed: true, configs: { [KEY_FILTERS]: list } }]],
      'systemUIManager/getForegroundAppInfo': onScreen
    })
  }));
}
const lines = (file) => (fs.existsSync(file) ? fs.readFileSync(file, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l)) : []);
const ours = (list) => list.find((f) => f.handler === 'handleHomePlusKeys');

test('reload guard: on the TV, Quick Settings up by itself as Home+\'s filter goes in is closed; a restart leaves the list alone', async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-reload-guard-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  fs.mkdirSync(path.join(dir, 'config'));
  fs.writeFileSync(path.join(dir, 'config', 'config.json'), JSON.stringify({ stremioAuthKey: 'preview', homeAsked: true, homeMode: 'watch', settingsKey: true }));
  const first = path.join(dir, 'luna-1.log'), second = path.join(dir, 'luna-2.log');
  const sets = (file) => lines(file).filter((c) => c.uri.endsWith('/setConfigs') && c.params);
  const closes = (file) => lines(file).filter((c) => c.uri.endsWith('.systemUIManager/closeByAppId') && c.params);
  let svc = await startTV(dir, first, LG_LIST, [[50, { returnValue: true, subscribed: true, foregroundAppInfo: [] }],
    [3000, { returnValue: true, foregroundAppInfo: [{ appId: QUICK_SETTINGS }] }]]);
  let placed;
  try {
    await until(() => sets(first).length === 1, 8000, 'Home+\'s filter in the list');
    placed = last(sets(first)).params.configs[KEY_FILTERS];
    await until(() => closes(first).length === 1, 8000, 'Quick Settings closed');
    assert.deepEqual(closes(first)[0].params, { appId: QUICK_SETTINGS });
    assert.match(fs.readFileSync(path.join(dir, 'service.log'), 'utf8'), /LG's Quick Settings came on screen by itself \d+ ms after Home\+ changed the list; closing it/);

    /* the filter's token: for the remote's keys, and nothing else */
    const token = /"X-Homeplus-Token", "([0-9a-f]{48})"/.exec(fs.readFileSync(ours(placed).file, 'utf8'))[1];
    assert.notEqual(token, svc.token, 'not the API\'s');
    assert.equal(fs.readFileSync(path.join(dir, 'config', 'key-token'), 'utf8'), token);
    if (process.platform !== 'win32') assert.equal(fs.statSync(path.join(dir, 'config', 'key-token')).mode & 0o777, 0o600);
    const as = { auth: false, headers: { 'X-Homeplus-Token': token } };
    assert.equal((await svc.call('POST', '/api/key', Object.assign({ body: { key: 'settings' } }, as))).status, 200);
    assert.equal((await svc.call('GET', '/api/home', as)).status, 403);
    assert.equal((await svc.call('POST', '/api/home', Object.assign({ body: { settingsKey: false } }, as))).status, 403);
    assert.equal((await svc.call('POST', '/api/key', { body: { key: 'settings' }, auth: false })).status, 403, 'no token');
  } finally {
    await svc.stop();
  }

  /* an update: the service starts again (on the TV's one port), and configd still has the filter (no reboot) */
  svc = await startTV(dir, second, placed, [[50, { returnValue: true, subscribed: true, foregroundAppInfo: [] }]], svc.port);
  try {
    await until(async () => (await svc.call('GET', '/api/home')).json.settingsKey.on === true, 8000, 'the key filter');
    await new Promise((resolve) => setTimeout(resolve, 1800)); /* (past the service's start-up apply, 1.5 s in) */
    assert.deepEqual(sets(second), [], 'the same filter: the list left alone');
    assert.ok(fs.existsSync(ours(placed).file));
    assert.doesNotMatch(fs.readFileSync(path.join(dir, 'service.log'), 'utf8'), /key filter: (settings|off)/);
  } finally {
    await svc.stop();
    rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  }
});
