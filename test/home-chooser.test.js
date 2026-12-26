/* Home Chooser (service/src/home_chooser.c): while it's installed it sets what the Home button opens, so Home+ leaves the
 * button to it and asks it for Home+ instead. The real service on the preview's stand-in webOS, with Home Chooser's
 * appinfo.json beside Home+'s folder. (Which webOS it keeps LG's key filters on, and when it comes and goes, are in
 * service/test/home_chooser_test.c.) */
'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, sleep, until, jsonLines } = require('./helpers');

const ID = 'org.webosbrew.homechooser';
const HP = 'com.github.pbalazaar.homeplus';
const KEY_FILTERS = 'com.webos.surfacemanager.keyFilters';
/* LG's list, short: Home+'s filter goes before handleSystemKeys */
const LG_LIST = [{ file: '/usr/lib/qt5/qml/KeyFilters/inputMethod.js', handler: 'handleInputMethodKeys' },
  { file: '/usr/lib/qt5/qml/KeyFilters/systemUi.js', handler: 'handleSystemKeys' },
  { file: '/usr/lib/qt5/qml/KeyFilters/systemUi.js', handler: 'handleHotkeys' }];
const CONFIGD = { getConfigs: [[100, { returnValue: true, subscribed: true, configs: { [KEY_FILTERS]: LG_LIST } }]] };

const tempDir = (name) => fs.mkdtempSync(path.join(os.tmpdir(), `homeplus-${name}-`));
function install(appsDir) {
  fs.mkdirSync(path.join(appsDir, ID), { recursive: true });
  fs.writeFileSync(path.join(appsDir, ID, 'appinfo.json'), JSON.stringify({ id: ID, title: 'Home Chooser' }));
}
const uninstall = (appsDir) => fs.rmSync(path.join(appsDir, ID), { recursive: true, force: true });

/* The real service, with Home Chooser installed (chooser) or not yet (install() later), on webOS release.
 * binds(hook): LG Input Hook's binds (none: it isn't installed); config: config.json to start with; apps: the
 * TV's apps (apps.txt); before(dir): anything else the test folder needs before the service starts. */
async function service(name, { chooser = true, release = 'Rockhopper release 9.2.1-2608 (x)', binds, config, subs = {}, env = {},
  apps = 'netflix|Netflix,com.webos.app.home|Home', before } = {}) {
  const dir = tempDir(name);
  fs.writeFileSync(path.join(dir, 'apps.txt'), apps);
  if (before) before(dir);
  const appsDir = path.join(dir, 'apps'), hook = path.join(dir, 'lginputhook'), lunaLog = path.join(dir, 'luna.log');
  fs.mkdirSync(path.join(appsDir, HP), { recursive: true });
  if (chooser) install(appsDir);
  fs.writeFileSync(path.join(dir, 'starfish-release'), release);
  fs.writeFileSync(path.join(dir, 'uptime'), '100.00 100.00\n'); /* (past the minute LG Input Hook's own script has) */
  if (binds) {
    fs.mkdirSync(hook);
    fs.writeFileSync(path.join(hook, 'keybinds.json'), JSON.stringify(binds(hook)));
  }
  if (config) {
    fs.mkdirSync(path.join(dir, 'config'));
    fs.writeFileSync(path.join(dir, 'config', 'config.json'), JSON.stringify(Object.assign({ stremioAuthKey: 'preview' }, config)));
  }
  const svc = await startService(dir, Object.assign({
    HOMEPLUS_APP_DIR: path.join(appsDir, HP), HOMEPLUS_INITD_DIR: path.join(dir, 'init.d'),
    HOMEPLUS_INPUTHOOK_BINDS: path.join(hook, 'keybinds.json'),
    HOMEPLUS_STARFISH_RELEASE: path.join(dir, 'starfish-release'), HOMEPLUS_HOME_CHOOSER_CHECK_MS: '300',
    HOMEPLUS_HOME_CHOOSER_DIR: path.join(dir, 'homechooser'),
    HOMEPLUS_UPTIME_FILE: path.join(dir, 'uptime'),
    HOMEPLUS_RECENTS_FILE: path.join(dir, 'recents.json'),
    HOMEPLUS_PREVIEW_LUNA_LOG: lunaLog, HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify(subs)
  }, config ? { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' } : {}, env));
  const calls = () => jsonLines(lunaLog);
  return {
    dir, appsDir, svc, calls,
    said: () => (fs.existsSync(path.join(dir, 'service.log')) ? fs.readFileSync(path.join(dir, 'service.log'), 'utf8') : ''),
    launches: (id) => calls().filter((c) => c.uri === 'luna://com.webos.applicationManager/launch' && c.params && c.params.id === id),
    sets: () => calls().filter((c) => c.uri.endsWith('/setConfigs')),
    binds: () => JSON.parse(fs.readFileSync(path.join(hook, 'keybinds.json'), 'utf8')),
    config: () => JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8')),
    async stop() {
      await svc.stop();
      fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
    }
  };
}

test('home chooser: with it installed, Home+ leaves the Home button to it, and asks it for Home+', async () => {
  const request = path.join(os.tmpdir(), `homeplus-hc-startup-${process.pid}`);
  const t = await service('hc-home', {
    config: { homeAsked: true, homeMode: 'watch', startupEnabled: true },
    binds: (hook) => ({ 773: { action: 'exec', command: `sh ${path.join(hook, 'homeplus-home.sh')}` },
      139: { action: 'exec', command: `sh ${path.join(hook, 'homeplus-settings.sh')}` }, 400: { action: 'launch', id: 'netflix' } }),
    /* an app quits, then LG Home comes to the front */
    subs: { getForegroundAppInfo: [[1500, { appId: 'netflix' }], [2000, { appId: '' }], [2600, { appId: 'com.webos.app.home' }]],
      getAppLifeEvents: [[1930, { event: 'close', appId: 'netflix' }], [1940, { event: 'stop', appId: 'netflix' }]] },
    env: { HOMEPLUS_PREVIEW_LUNA_METHOD: 'startup', HOMEPLUS_PREVIEW_LUNA_REQUEST: request }
  });
  try {
    await until(() => !t.binds()['773'], 4000, 'Home+\'s Home bind to go');
    assert.deepEqual(Object.keys(t.binds()).sort(), ['139', '400'], 'its Settings bind, and a bind that isn\'t Home+\'s, stay');
    const home = (await t.svc.call('GET', '/api/home')).json;
    assert.equal(home.mode, 'chooser');
    assert.equal(home.noFlashAvailable, false);
    assert.deepEqual(home.settingsKey, { available: true, on: true }, 'LG Input Hook still takes the Settings key');
    assert.equal((await t.svc.call('GET', '/api/status', { auth: false })).json.homeMode, 'chooser');

    /* at startup (the boot script asks), Home+ isn't opened: the TV opens what it would */
    fs.writeFileSync(request, '{}');
    await until(() => fs.existsSync(request + '.response'), 3000, 'startup to answer');
    assert.deepEqual(JSON.parse(fs.readFileSync(request + '.response', 'utf8')), { returnValue: true, launched: false });

    await until(() => t.calls().some((c) => c.said && c.said.appId === 'com.webos.app.home'), 5000, 'LG Home in front');
    await sleep(800);
    assert.deepEqual(t.launches(HP), [], 'Home+ opened neither after the app quit nor over LG Home');

    const asked = await t.svc.call('POST', '/api/home', { body: { chooser: true, asked: true } });
    assert.equal(asked.status, 200, JSON.stringify(asked.json));
    assert.deepEqual(t.launches(ID).map((c) => c.params), [{ id: ID, params: { request: HP } }]);
    assert.equal(t.config().homeAsked, true);

    const system = await t.svc.call('POST', '/api/home', { body: { defaultHome: true } });
    assert.equal(system.status, 500);
    assert.match(system.json.errorText, /Home Chooser/);
  } finally {
    await t.stop();
    fs.rmSync(request + '.response', { force: true });
  }
});

/* As the TV starts, Home Chooser puts the launcher that was chosen in LG Home's place, some 20 s later: where that's Home+, it
 * opens by itself, once */
test('home chooser: with Home+ chosen in it, Home+ opens over LG Home as the TV starts, once', async () => {
  const request = path.join(os.tmpdir(), `homeplus-hc-chosen-${process.pid}`);
  const history = (t) => fs.readFileSync(path.join(t.dir, 'homeplus-boots.log'), 'utf8');
  const t = await service('hc-chosen', {
    config: { homeAsked: true },
    subs: { getForegroundAppInfo: [[1500, { appId: 'com.webos.app.home' }], [2300, { appId: HP }], [2600, { appId: 'com.webos.app.home' }], [2900, { appId: HP }]] },
    before(dir) {
      fs.mkdirSync(path.join(dir, 'homechooser'));
      fs.writeFileSync(path.join(dir, 'homechooser', 'home'), HP);
      fs.writeFileSync(path.join(dir, 'homechooser', 'homekey'), '');
    },
    env: { HOMEPLUS_PREVIEW_LUNA_METHOD: 'startup', HOMEPLUS_PREVIEW_LUNA_REQUEST: request }
  });
  try {
    fs.writeFileSync(request, '{}');
    await until(() => fs.existsSync(request + '.response'), 3000, 'startup to answer');
    await until(() => t.launches(HP).length, 5000, 'Home+ to be opened');
    assert.match(t.said(), /home takeover \(start-up\) -> com\.github\.pbalazaar\.homeplus ok/);
    await until(() => /up 100s: Home\+ in front\n/.test(history(t)), 5000, 'the start-ups\' history to say when it was there');
    await until(() => t.calls().filter((c) => c.said && c.said.appId === HP).length === 2, 5000, 'LG Home and Home+ in front again');
    await sleep(300);
    assert.equal(t.launches(HP).length, 1, 'opened once');
    assert.equal(history(t).match(/in front/g).length, 1);
  } finally {
    await t.stop();
    fs.rmSync(request + '.response', { force: true });
  }
});

/* No LG Input Hook, as on a C3 that has only Home+'s key filter */
test('home chooser: on webOS 6 to 9 Home+\'s key filter leaves Home Chooser\'s list, and comes back once it\'s gone', async () => {
  const t = await service('hc-filter', { chooser: false, config: { homeAsked: true, homeMode: 'watch', settingsKey: true }, subs: CONFIGD });
  const ours = (c) => (c.params.configs[KEY_FILTERS] || []).some((f) => f.handler === 'handleHomePlusKeys');
  try {
    await until(() => t.sets().some(ours), 5000, 'Home+\'s filter in the list');
    install(t.appsDir);
    await until(() => !ours(t.sets().at(-1)), 5000, 'Home+\'s filter out of the list');
    /* (configd's volatile value cleared: LG's own list again, which Home Chooser's watcher answers with its own) */
    assert.equal(t.sets().at(-1).params.configs[KEY_FILTERS], null);
    const home = (await t.svc.call('GET', '/api/home')).json;
    assert.equal(home.mode, 'chooser');
    assert.deepEqual(home.settingsKey, { available: false, on: false }, 'nothing here takes the key now');
    const r = await t.svc.call('POST', '/api/home', { body: { inputKey: true } });
    assert.equal(r.status, 500);
    assert.match(r.json.errorText, /LG Input Hook/);

    const n = t.sets().length;
    uninstall(t.appsDir);
    await until(() => t.sets().length > n && ours(t.sets().at(-1)), 5000, 'Home+\'s filter back');
    assert.equal((await t.svc.call('GET', '/api/home')).json.mode, 'watch');
  } finally {
    await t.stop();
  }
});

test('home chooser: on webOS 10 and later Home+\'s key filter may take Settings, and never Home', async () => {
  const t = await service('hc-filter10', { release: 'Rockhopper release 10.1.0-1 (x)', subs: CONFIGD,
    config: { homeAsked: true, homeMode: 'redirect', settingsKey: true } });
  try {
    await until(async () => (await t.svc.call('GET', '/api/home')).json.settingsKey.on, 5000, 'the Settings key\'s filter');
    const placed = t.sets().at(-1).params.configs[KEY_FILTERS].find((f) => f.handler === 'handleHomePlusKeys');
    assert.match(fs.readFileSync(placed.file, 'utf8'), /var homeplusKeys = \{"home":false,"settings":true,"input":false\};/);
    assert.equal((await t.svc.call('GET', '/api/home')).json.mode, 'chooser');
  } finally {
    await t.stop();
  }
});

test('home chooser: Default Home App goes back to LG Home when Home Chooser comes', async () => {
  const t = await service('hc-default', { chooser: false, env: { HOMEPLUS_PREVIEW_DEFAULT_HOME: 'supported' } });
  try {
    const on = await t.svc.call('POST', '/api/home', { body: { defaultHome: true } });
    assert.equal(on.status, 200, JSON.stringify(on.json));
    assert.equal(on.json.mode, 'system');
    install(t.appsDir);
    await until(async () => (await t.svc.call('GET', '/api/home')).json.defaultHomeEnabled === false, 5000, 'Default Home off');
    assert.equal((await t.svc.call('GET', '/api/home')).json.mode, 'chooser');
    assert.equal(t.calls().filter((c) => c.uri.endsWith('/setDefaultApp')).at(-1).params.appId, 'com.webos.app.home');
  } finally {
    await t.stop();
  }
});

/* No Flash left mounted by an earlier run (an update stops the service without unmounting it), and Home Chooser
 * installed since: Home+'s redirect over LG Home's page goes, and no one else's bind does. LG Home here is a web
 * app whose page can be redirected (the C3's is native), and /proc/self/mountinfo is the test's. */
test('home chooser: No Flash an earlier run left mounted is unmounted, and no one else\'s bind', async () => {
  const bind = (id, root, at) => `${id} 25 179:12 ${root} ${at} rw,relatime - ext4 /dev/mmcblk0p12 rw`;
  for (const other of [null, '/other/page.html']) {
    const t = await service('hc-left', { apps: 'netflix|Netflix', env: { HOMEPLUS_PREVIEW_REDIRECT: '1' },
      config: { homeAsked: true, homeMode: 'redirect' },
      before: (dir) => {
        const page = path.join(dir, 'lg-home', 'index.html');
        fs.writeFileSync(path.join(dir, 'mountinfo'), [bind(30, '/homechooser-runtime/home-gate', '/usr/bin/com.webos.app.home'),
          bind(36, '/lib/homeplus/home-redirect.html', page)].concat(other ? [bind(40, other, page)] : []).join('\n') + '\n');
      } });
    const page = path.join(t.dir, 'lg-home', 'index.html'), callsFile = path.join(t.dir, 'mount-calls');
    const mounts = () => jsonLines(callsFile);
    const closes = () => t.calls().filter((c) => c.uri.endsWith('/closeByAppId') && c.params && c.params.id === 'com.webos.app.home');
    try {
      if (other) await until(() => t.said().includes('Home Chooser is installed'), 5000, 'Home Chooser seen');
      else await until(() => t.said().includes('unmounted the redirect an earlier run left'), 5000, 'the redirect unmounted');
      /* (Settings saving the Home button looks again, and answers once it has) */
      const saved = await t.svc.call('POST', '/api/home', { body: { asked: true } });
      assert.equal(saved.status, 200, JSON.stringify(saved.json));
      assert.deepEqual(mounts(), other ? [] : [{ cmd: 'umount', args: [page] }], other ? 'the bind on top isn\'t Home+\'s' : 'once, LG Home\'s page');
      assert.equal(closes().length, other ? 0 : 1, 'LG Home closed so that it loads its own page');
      const home = (await t.svc.call('GET', '/api/home')).json;
      assert.equal(home.mode, 'chooser');
      assert.equal(home.noFlashActive, false);
    } finally {
      await t.stop();
    }
  }
});

/* LG Input Hook's "Launch App: Home+" on Home, made while Home Chooser is installed: Home+ makes its other binds its
 * own, as ever, but not that one (the Home button is Home Chooser's), and doesn't take it away either */
test('home chooser: a Home bind made for Home+ while it\'s installed stays as it was made', async () => {
  const t = await service('hc-bind', { binds: () => ({}) });
  const hook = path.join(t.dir, 'lginputhook');
  try {
    await until(() => t.said().includes('Home Chooser is installed'), 5000, 'Home Chooser seen');
    await sleep(300); /* (what it does then: the Home bind Home+ had goes) */
    fs.writeFileSync(path.join(hook, 'keybinds.json'), JSON.stringify({ 773: { action: 'launch', id: HP },
      139: { action: 'exec', command: `sh ${path.join(__dirname, '..', 'service', 'settings-key.sh')}` } }));
    await until(() => (t.binds()['139'] || {}).command === `sh ${path.join(hook, 'homeplus-settings.sh')}`, 5000, '0.11\'s Settings bind made Home+\'s');
    await sleep(800);
    assert.deepEqual(t.binds()['773'], { action: 'launch', id: HP });
  } finally {
    await t.stop();
  }
});

/* There, LG Input Hook is all that can take the Settings and Input keys. Its start-up script deletes itself after one failed
 * start; then it doesn't run, and LG's own Quick Settings and Input picker open. (service/test/home_test.c has the rest) */
const HOOK_START = 'luna://org.webosbrew.inputhook.service/start';
const OUR_BINDS = (hook) => ({ 139: { action: 'exec', command: `sh ${path.join(hook, 'homeplus-settings.sh')}` } });

test('home chooser: LG Input Hook with a bind of Home+\'s is started when it isn\'t running', async () => {
  const t = await service('hc-hook-stopped', { binds: OUR_BINDS, subs: CONFIGD, env: { HOMEPLUS_PREVIEW_HOOK: 'stopped' } });
  try {
    await until(() => t.said().includes('LG Input Hook wasn\'t running'), 5000, 'its start');
    assert.match(t.said(), /Its start said \{"returnValue":true,"response":"Started\."\}, and it's loaded now/);
    const home = (await t.svc.call('GET', '/api/home')).json;
    assert.deepEqual([home.settingsKey, home.inputKey], [{ available: true, on: true }, { available: true, on: false }]);
    await sleep(500);
    assert.equal(t.calls().filter((c) => c.uri === HOOK_START).length, 1, 'once');
    assert.deepEqual(t.binds(), OUR_BINDS(path.join(t.dir, 'lginputhook')), 'the binds are as they were');
  } finally {
    await t.stop();
  }
});

test('home chooser: with LG Input Hook not starting, the Settings button isn\'t said to be on', async () => {
  const t = await service('hc-hook-broken', { binds: OUR_BINDS, subs: CONFIGD,
    env: { HOMEPLUS_PREVIEW_HOOK: 'broken', HOMEPLUS_BINDS_RETRY_MS: '150' } });
  const starts = () => t.calls().filter((c) => c.uri === HOOK_START).length;
  const key = async () => (await t.svc.call('GET', '/api/home')).json.settingsKey;
  try {
    await until(() => starts() === 3, 5000, 'three tries');
    await sleep(500);
    assert.equal(starts(), 3, 'and no more');
    assert.match(t.said(), /Service does not exist: org\.webosbrew\.inputhook\.service/);
    assert.deepEqual(await key(), { available: true, on: false });

    const r = await t.svc.call('POST', '/api/home', { body: { settingsKey: true } });
    assert.equal(r.status, 500);
    assert.equal(r.json.errorText, 'LG Input Hook didn’t start. Open its app once.');
    assert.deepEqual(t.binds(), OUR_BINDS(path.join(t.dir, 'lginputhook')), 'the bind stays, for when it does');

    fs.writeFileSync(path.join(t.dir, 'inputhook'), ''); /* its app has loaded it */
    assert.deepEqual(await key(), { available: true, on: true });
  } finally {
    await t.stop();
  }
});

/* Waking from standby: without Home Chooser, Home+ comes back (it was in front before standby; or Open Home+ at Startup
 * with the default Home, the TV waking to a blank screen); with it, what the TV wakes into is Home Chooser's to say */
const SYSTEM_STARTUP = { homeAsked: true, homeMode: 'watch', homeOverride: true, defaultHomeEnabled: true, startupEnabled: true };
for (const [name, front, config, env] of [
  ['Home+ in front before standby, Live TV after', 'com.webos.app.livetv'],
  ['the default Home and Open Home+ at Startup, a blank screen after', '', SYSTEM_STARTUP, { HOMEPLUS_PREVIEW_POWER_REASON: 'remoteKey' }]
]) {
  test(`home chooser: waking from standby is left to it (${name})`, async () => {
    for (const chooser of [false, true]) {
      const t = await service('hc-wake', { chooser, config, env, subs: {
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: front }]]
      } });
      try {
        if (!chooser) {
          await until(() => t.launches(HP).length, 2500, 'Home+ after the wake, without Home Chooser');
          continue;
        }
        await until(() => t.calls().some((c) => c.uri.endsWith('/getForegroundAppInfo') && c.said && c.said.appId === front), 2500, 'the screen after the wake');
        await sleep(1500);
        assert.deepEqual(t.launches(HP), [], 'Home+ isn\'t opened after the wake');
      } finally {
        await t.stop();
      }
    }
  });
}
