/* LG's Quick Settings coming up by itself as the compositor rebuilds its key filters (service/src/reload_guard.c): the
 * real service on the preview harness's stand-in TV, whose configd has the C3's list and no LG Input Hook. (Which panel
 * is closed, and which left open, is in service/test/reload_guard_test.c.) */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, until } = require('./helpers');

const QUICK_SETTINGS = 'com.webos.app.quicksettings';
const KEY_FILTERS = 'com.webos.surfacemanager.keyFilters';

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
    placed = sets(first).at(-1).params.configs[KEY_FILTERS];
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
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  }
});
