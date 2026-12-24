/* Home+'s key filter in LG's compositor (service/src/keyfilter.c): the remote's Home, Settings and Input keys without LG
 * Input Hook. The real service on the preview harness's stand-in TV, whose configd has the C3's list; the filter it
 * writes, run in a stand-in for the compositor's key filter shell. (What it does with configd's list, whatever configd
 * says, is in service/test/keyfilter_test.c.) */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const http = require('http');
const os = require('os');
const path = require('path');
const vm = require('vm');
const { startService, until, sleep } = require('./helpers');

const KEY_FILTERS = 'com.webos.surfacemanager.keyFilters';
const KF = '/usr/lib/qt5/qml/KeyFilters/';
/* the C3's list (webOS 23, configd's base layer), as getConfigs gave it on 2026-10-29 */
const entries = (list) => list.map(([file, handler]) => ({ handler, file: `${KF}${file}.js` }));
const LG_LIST = entries([
  ['preProcess', 'handleKeyBlockByApp'], ['systemUi', 'handleScreenSaver'], ['appLaunch', 'handleHotelmode'],
  ['appLaunch', 'handleAccessibility'], ['appLaunch', 'handleAvReset'], ['appLaunch', 'handleFreeSyncInfo'],
  ['appLaunch', 'handleFactoryReset'], ['appLaunch', 'handlePanelUTTUsbDownload'], ['appLaunch', 'handleExternalVendorOverlays'],
  ['appLaunch', 'handleLowSpeedDataBroadcast'], ['systemUi', 'handleGamepadKeys'], ['systemUi', 'handleSystemKeys'],
  ['appLaunch', 'handleHotkeys'], ['appLaunch', 'handleCPHotkeys'], ['appLaunch', 'handleFactoryKeys'],
  ['appLaunch', 'handleTvhotkeyAppLaunch'], ['appLaunch', 'handleLocalKeys'], ['systemUi', 'handleMagicNumber']
]);
/* webOS 4.0's (firmware 05.50.70, as Home Chooser's notes on it have it) */
const LG_LIST_4 = entries([
  ['systemUi', 'handleScreenSaver'], ['appLaunch', 'handleAccessibility'], ['appLaunch', 'handleAvReset'],
  ['systemUi', 'handleMagnifier'], ['appLaunch', 'handleLowSpeedDataBroadcast'], ['systemUi', 'handleSystemKeys'],
  ['appLaunch', 'handleHotkeys'], ['appLaunch', 'handleCPHotkeys'], ['appLaunch', 'handleFactoryKeys'],
  ['appLaunch', 'handleTvhotkeyAppLaunch'], ['appLaunch', 'handleLocalKeys'], ['systemUi', 'handleMagicNumber']
]);
const configdSays = (list) => JSON.stringify({ getConfigs: [[100, { returnValue: true, subscribed: true, configs: { [KEY_FILTERS]: list } }]] });
const handlers = (list) => list.map((f) => f.handler);
const ID = 'com.github.pbalazaar.homeplus';
const KEY = { home: 0x01000053, settings: 0x0200001b, input: 0x0200002f, up: 0x01000013 }; /* (any distinct numbers do) */
const Accepted = 1, NextPolicy = 2; /* (the shell's KeyPolicy) */

/* The service on that TV, once it has heard configd's list; clean() stops it and takes its folder */
async function onTV(env = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-keyfilter-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  const lunaLog = path.join(dir, 'luna.log');
  const svc = await startService(dir, Object.assign({
    HOMEPLUS_INPUTHOOK_BINDS: path.join(dir, 'no-lginputhook', 'keybinds.json'),
    HOMEPLUS_APP_DIR: path.join(dir, 'app'), HOMEPLUS_INITD_DIR: path.join(dir, 'init.d'),
    HOMEPLUS_PREVIEW_LUNA_LOG: lunaLog,
    HOMEPLUS_PREVIEW_SUBSCRIPTIONS: configdSays(LG_LIST)
  }, env));
  const home = async (body) => (await svc.call(body ? 'POST' : 'GET', '/api/home', { body })).json;
  await until(async () => (await home()).noFlashAvailable, 8000, 'the key filter');
  return {
    dir, svc, home,
    sets: () => fs.readFileSync(lunaLog, 'utf8').trim().split('\n').map((l) => JSON.parse(l)).filter((c) => c.uri.endsWith('/setConfigs')),
    config: () => JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8')),
    async clean() {
      await svc.stop();
      fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
    }
  };
}

/* The compositor's key filter shell, as LG's StarfishKeyFilterShell.js gives one: its helpers, and the
 * filter included into it. send(): what lunaCall sent, each with its callback; xhrs: the requests made
 * (answer(status) answers one); timers: genericTimer's (fire() runs one). */
function shell(source, helpers = {}) {
  const sent = [], xhrs = [], timers = [];
  class Request {
    constructor() { this.readyState = 0; this.status = 0; this.headers = {}; xhrs.push(this); }
    open(method, url) { this.method = method; this.url = url; this.readyState = 1; }
    setRequestHeader(name, value) { this.headers[name] = value; }
    send(body) { this.body = body; }
    abort() { this.aborted = true; }
    answer(status) { this.status = status; this.readyState = 4; this.onreadystatechange(); }
  }
  const ctx = vm.createContext(Object.assign({
    Qt: { Key_Super_L: KEY.home, Key_Up: KEY.up },
    WebOS: { Key_webOS_Settings: KEY.settings, Key_webOS_InputSource: KEY.input },
    KeyPolicy: { NotAccepted: 0, Accepted: 1, NextPolicy: 2 },
    lunaCall: { appId: 'com.webos.starfish.keyfilters', send: (service, method, p, cb) => sent.push({ uri: service + method, params: JSON.parse(p), cb }) },
    genericTimer: {
      set: (ms, fn) => timers.push({ ms, fn, on: true }),
      cancel: (id) => { timers[id - 1].on = false; }
    },
    XMLHttpRequest: Request,
    bootManager: { bootFirstUse: false }, systemPropertyService: { powerOnlyMode: false },
    modalAlert: { visible: false }, settingsService: { disableHome: false }
  }, helpers));
  vm.runInContext(source, ctx);
  ctx.init();
  const press = (key, pressed = true, repeat = false) => ctx.handleHomePlusKeys(key, pressed, repeat);
  const fire = () => timers.filter((t) => t.on).forEach((t) => { t.on = false; t.fn(); });
  return { ctx, sent, xhrs, timers, press, fire };
}

/* The filter the service writes with these keys turned on in Settings */
let tv;
test.before(async () => { tv = await onTV(); });
test.after(async () => { if (tv) await tv.clean(); });
async function filterFor({ home = false, settings = false, input = false }) {
  await tv.home({ mode: home ? 'redirect' : 'watch', asked: true });
  await tv.home({ settingsKey: settings });
  await tv.home({ inputKey: input });
  const files = fs.readdirSync(path.join(tv.dir, 'config')).filter((f) => f.startsWith('keyfilter-'));
  assert.equal(files.length, 1, 'one filter');
  return fs.readFileSync(path.join(tv.dir, 'config', files[0]), 'utf8');
}

test('key filter: keys it wasn\'t asked to take go on to LG\'s filters', async () => {
  const t = shell(await filterFor({ settings: true }));
  assert.equal(t.press(KEY.home), NextPolicy);
  assert.equal(t.press(KEY.input), NextPolicy);
  assert.equal(t.press(KEY.up), NextPolicy);
  assert.deepEqual(t.sent, []);
  assert.deepEqual(t.xhrs, []);
});

test('key filter: Home opens Home+, or LG\'s home screen when Home+ doesn\'t open', async () => {
  const t = shell(await filterFor({ home: true }));
  assert.equal(t.press(KEY.home), Accepted);
  assert.equal(t.press(KEY.home, true, true), Accepted, 'held: nothing more');
  assert.equal(t.press(KEY.home, false), Accepted, 'let go: nothing more');
  assert.equal(t.sent.length, 1);
  assert.deepEqual(t.sent[0].params, { id: ID });
  assert.equal(t.sent[0].uri, 'com.webos.applicationManager/launch');
  t.sent[0].cb('{"returnValue": true}'); /* (lunaCall's answers are JSON text) */
  assert.equal(t.sent.length, 1, 'Home+ opened');
  t.press(KEY.home);
  t.sent[1].cb('{"returnValue": false, "errorCode": -101, "errorText": "not found"}'); /* Home+ is gone */
  assert.deepEqual(t.sent.at(-1).params, { id: 'com.webos.app.home' });
  assert.equal(t.sent.length, 3);
});

test('key filter: Settings and Input ask Home+\'s service, with the keys\' own token', async () => {
  const t = shell(await filterFor({ settings: true, input: true }));
  assert.equal(t.press(KEY.settings), Accepted);
  assert.equal(t.press(KEY.settings, false), Accepted, 'let go: nothing more');
  assert.equal(t.press(KEY.input), Accepted);
  assert.equal(t.xhrs.length, 2);
  const token = fs.readFileSync(path.join(tv.dir, 'config', 'key-token'), 'utf8');
  for (const [i, key] of [[0, 'settings'], [1, 'input']]) {
    const r = t.xhrs[i];
    assert.equal(r.method, 'POST');
    assert.equal(r.url, `http://127.0.0.1:${tv.svc.port}/api/key`);
    assert.equal(r.headers['X-Homeplus-Token'], token);
    assert.deepEqual(JSON.parse(r.body), { key });
    r.answer(200);
  }
  t.fire(); /* (the 2-s timers, cancelled by the answers) */
  assert.deepEqual(t.sent, [], 'nothing of LG\'s');
});

test('key filter: LG\'s Quick Settings or Input picker when the service doesn\'t answer, once', async () => {
  const t = shell(await filterFor({ settings: true, input: true }));
  t.press(KEY.settings);
  t.xhrs[0].answer(0); /* (nothing listening: Home+ is gone) */
  t.fire();
  assert.deepEqual(t.sent.map((s) => [s.uri, s.params]), [['com.webos.service.systemUIManager/launch', { appId: 'com.webos.app.quicksettings' }]]);
  t.press(KEY.input);
  t.fire(); /* 2 s and no answer */
  t.xhrs[1].answer(200); /* (late) */
  assert.deepEqual(t.sent.at(-1).params, { appId: 'com.webos.app.quickinputpicker' });
  assert.equal(t.xhrs[1].aborted, true);
  assert.equal(t.sent.length, 2);
});

test('key filter: keys LG would ignore just now go on to LG\'s own filters', async () => {
  const all = await filterFor({ home: true, settings: true, input: true });
  const firstUse = shell(all, { bootManager: { bootFirstUse: true } });
  for (const k of [KEY.home, KEY.settings, KEY.input]) assert.equal(firstUse.press(k), NextPolicy, 'in LG\'s first-time setup');
  const powerOnly = shell(all, { bootManager: { bootFirstUse: true }, systemPropertyService: { powerOnlyMode: true } });
  assert.equal(powerOnly.press(KEY.home), Accepted, 'LG takes keys then too');
  const alert = shell(all, { modalAlert: { visible: true } });
  assert.equal(alert.press(KEY.home), NextPolicy, 'under an alert, LG ignores Home');
  assert.equal(alert.press(KEY.settings), Accepted);
  assert.equal(shell(all, { settingsService: { disableHome: true } }).press(KEY.home), NextPolicy);
  const bare = shell(all, { bootManager: undefined, modalAlert: undefined });
  assert.equal(bare.press(KEY.home), Accepted, 'helpers LG\'s shell didn\'t give: the key is taken');
});

test('key filter: without LG Input Hook, Settings offers the buttons and No Flash, and the filter takes the keys', async () => {
  const t = await onTV();
  try {
    const home = await t.home();
    assert.equal(home.noFlashAvailable, true, 'LG\'s home can\'t be redirected here, and the key filter can take Home');
    assert.deepEqual(home.inputKey, { available: true, on: false });

    assert.deepEqual((await t.home({ settingsKey: true })).settingsKey, { available: true, on: true });
    const ours = (list) => list.find((f) => f.handler === 'handleHomePlusKeys');
    const placed = t.sets().at(-1).params;
    assert.equal(placed.volatile, true);
    const file = ours(placed.configs[KEY_FILTERS]).file;
    assert.equal(path.dirname(file), path.join(t.dir, 'config'));
    assert.deepEqual(handlers(placed.configs[KEY_FILTERS]).slice(10, 13), ['handleGamepadKeys', 'handleHomePlusKeys', 'handleSystemKeys']);

    /* the Settings key, through the filter the service wrote, to the service itself */
    const lg = shell(fs.readFileSync(file, 'utf8'));
    lg.ctx.XMLHttpRequest = class {
      open(method, url) { this.method = method; this.url = url; this.headers = {}; }
      setRequestHeader(name, value) { this.headers[name] = value; }
      send(body) {
        const req = http.request(this.url, { method: this.method, headers: this.headers }, (res) => {
          res.resume();
          res.on('end', () => { this.status = res.statusCode; this.readyState = 4; this.onreadystatechange(); });
        });
        req.end(body);
      }
      abort() {}
    };
    let answered = 0;
    lg.ctx.genericTimer = { set: () => 1, cancel: () => { answered++; } };
    assert.equal(lg.press(KEY.settings), Accepted);
    await until(() => answered === 1, 5000, 'the service to answer the filter');
    assert.deepEqual(lg.sent, [], 'it did: nothing of LG\'s from the filter');

    assert.equal((await t.home({ mode: 'redirect', asked: true })).noFlashActive, true);
    assert.match(fs.readFileSync(ours(t.sets().at(-1).params.configs[KEY_FILTERS]).file, 'utf8'), /"home":true,"settings":true/);

    const removed = (await t.svc.call('POST', '/api/uninstall')).json;
    assert.equal(removed.keyFilter, true);
    assert.equal(t.sets().at(-1).params.configs[KEY_FILTERS], null, 'out of the compositor\'s list');
  } finally {
    await t.clean();
  }
});

/* The same TV, its configd not answering setConfigs: without LG Input Hook nothing else catches the keys */
test('key filter: a button configd doesn\'t take stays as it was, and Settings hears why', async () => {
  const t = await onTV({ HOMEPLUS_PREVIEW_LUNA_SILENT: 'setConfigs$', HOMEPLUS_LUNA_TIMEOUT_MS: '300' });
  try {
    const r = await t.svc.call('POST', '/api/home', { body: { settingsKey: true } });
    assert.equal(r.status, 500, 'Settings hears it didn\'t change');
    assert.match(r.json.errorText, /key filter/);
    assert.deepEqual((await t.home()).settingsKey, { available: true, on: false });
    assert.notEqual(t.config().settingsKey, true, 'not kept as on');
    const home = await t.svc.call('POST', '/api/home', { body: { mode: 'redirect' } });
    assert.equal(home.status, 500);
    assert.match(home.json.errorText, /key filter/);
  } finally {
    await t.clean();
  }
});

/* That TV again. A setting saved while configd is being asked isn't undone when the button is put back as it was. */
test('key filter: what\'s saved while configd is asked about a button is still there when it doesn\'t take it', async () => {
  const t = await onTV({ HOMEPLUS_PREVIEW_LUNA_SILENT: 'setConfigs$', HOMEPLUS_LUNA_TIMEOUT_MS: '1000' });
  try {
    const change = t.svc.call('POST', '/api/home', { body: { settingsKey: true } }).catch((e) => e); /* (waits a second on configd, in vain) */
    await sleep(300);
    assert.equal((await t.svc.call('POST', '/api/prefs', { body: { sounds: false } })).status, 200); /* a setting, changed meanwhile */
    assert.equal((await change).status, 500, 'Settings hears the button didn\'t change');
    const cfg = t.config();
    assert.equal(cfg.prefs.sounds, false, 'still as it was set');
    assert.notEqual(cfg.settingsKey, true, 'and the button is as it was');
  } finally {
    await t.clean();
  }
});

test('key filter: on webOS 4.0 the compositor opens LG\'s home, and the Settings and Input keys stay LG\'s', async () => {
  const t = await onTV({ HOMEPLUS_PREVIEW_WEBOS4: '1', HOMEPLUS_PREVIEW_SUBSCRIPTIONS: configdSays(LG_LIST_4) });
  try {
    await until(async () => (await t.home()).noFlashActive, 8000, 'the filter to take Home as the service starts (the harness\'s config: watch)');
    await until(async () => !(await t.home()).overlayAvailable, 8000, 'the TV to say what it lacks');
    const home = await t.home(), none = { available: false, on: false };
    assert.deepEqual([home.settingsKey, home.inputKey], [none, none], 'nothing goes over another app there');
    assert.equal(home.lgHomeApp, false);
    assert.equal(home.defaultHomeAvailable, false);
    assert.equal(home.defaultHomeReason, 'This TV has not reported support for a default Home app');
    const refused = await t.svc.call('POST', '/api/home', { body: { settingsKey: true } });
    assert.ok(refused.status >= 400);
    assert.match(refused.json.errorText, /can’t show the Control Center over other apps/);

    for (const mode of ['redirect', 'watch']) { /* (nothing would say that LG's home has come up, so it's the same) */
      assert.equal((await t.home({ mode, asked: true })).noFlashActive, true, mode);
      const placed = t.sets().at(-1).params.configs[KEY_FILTERS];
      assert.deepEqual(handlers(placed).slice(4, 7), ['handleLowSpeedDataBroadcast', 'handleHomePlusKeys', 'handleSystemKeys']);
      assert.equal(placed.length, LG_LIST_4.length + 1);
      const opened = [];
      const lg = shell(fs.readFileSync(placed[5].file, 'utf8'), {
        global: { prepareToGoHome: () => opened.push('prepareToGoHome'), goHome: () => opened.push('goHome') }
      });
      assert.equal(lg.press(KEY.settings), NextPolicy);
      assert.equal(lg.press(KEY.input), NextPolicy);
      assert.equal(lg.press(KEY.home), Accepted);
      assert.deepEqual(lg.sent[0].params, { id: ID });
      lg.sent[0].cb('{"returnValue": true}');
      assert.deepEqual(opened, [], 'Home+ opened');
      lg.press(KEY.home);
      lg.sent[1].cb('{"returnValue": false, "errorCode": -101, "errorText": "not found"}'); /* Home+ is gone */
      assert.deepEqual(opened, ['prepareToGoHome', 'goHome'], 'as LG\'s own filter does it');
      assert.equal(lg.sent.length, 2, 'there\'s no app of LG\'s to open');
    }
    assert.equal((await t.home({ mode: 'off' })).noFlashActive, false);
    assert.equal(t.sets().at(-1).params.configs[KEY_FILTERS], null, 'LG\'s list again');
  } finally {
    await t.clean();
  }
});
