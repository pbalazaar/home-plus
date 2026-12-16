/* Overlay launch-event race regression tests (Node 8.12+ compatible so runtime.test.js runs them
 * on every webOS target runtime). Covers early opened/closed/failed events arriving before the
 * awaited systemUIManager/launch Luna call answers. */
'use strict';

const test = require('node:test');
const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const createOverlay = require('../service/overlay');
const lang = require('../service/lang');
const png = require('../service/png');
const remove = require('../service/remove');

const sleep = (ms) => new Promise((done) => setTimeout(done, ms));

function makeOverlayFixture(t, lunaHandler) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-ov-unit-'));
  const appDir = path.join(dir, 'app');
  const qmlDir = path.join(appDir, 'qml');
  const framesIn = path.join(dir, 'frames');
  fs.mkdirSync(appDir);
  fs.mkdirSync(qmlDir);
  fs.mkdirSync(framesIn);
  fs.writeFileSync(path.join(qmlDir, 'ControlCenter.qml'), '// stub\n');

  const calls = [];
  let quickSettingsCalls = 0, inputPickerCalls = 0;
  const ov = createOverlay({
    appDir,
    nativeId: 'com.github.pbalazaar.homeplus',
    port: 47823,
    token: 'tok',
    appMgr: 'luna://com.webos.applicationManager',
    settingsApps: [],
    luna: (uri, params) => {
      calls.push({ uri, params });
      return lunaHandler(uri, params);
    },
    log: () => {},
    readConfig: () => ({ prefs: { reduceTransparency: true } }),
    lang,
    png,
    remove,
    control: { state: async () => ({ controls: [], inputs: [] }) },
    homeChooser: { installed: () => false, request: async () => {} },
    picCapture: null,
    settingsKeyState: () => ({ on: true }),
    keyState: () => ({ on: false }),
    inputKey: '241',
    apiRunning: async () => ({ apps: [] }),
    imageFile: async () => '',
    emit: () => {},
    clearWake: () => {},
    isUninstalling: () => false,
    getLastForeground: () => 'netflix',
    quickSettings: async () => { quickSettingsCalls++; },
    inputPicker: async () => { inputPickerCalls++; },
    openedTimeoutMs: 120,
    framesIn,
    skipStaleCleanup: true
  });
  t.after(() => {
    ov.stop();
    remove.rmSync(dir, { recursive: true, force: true });
  });
  return {
    ov,
    calls,
    framesIn,
    fallbacks: () => ({ qs: quickSettingsCalls, ip: inputPickerCalls })
  };
}

test('overlay lifecycle: opened arriving before systemUIManager/launch resolves keeps overlay open without fallback', async (t) => {
  let resolveLaunch;
  const launchStarted = new Promise((r) => {
    const f = makeOverlayFixture(t, (uri) => {
      if (uri.endsWith('/launch')) {
        r();
        return new Promise((done) => { resolveLaunch = done; });
      }
      return Promise.resolve({ returnValue: true });
    });
    t._fixture = f;
  });
  const f = t._fixture;

  const opening = f.ov.open('');
  await launchStarted;
  // Panel reports opened before Luna's launch reply comes back.
  await f.ov.event({ event: 'opened' });
  resolveLaunch({ returnValue: true });
  assert.strictEqual(await opening, true);
  assert.strictEqual(f.ov.isOpen(), true);

  await sleep(220);
  assert.strictEqual(f.ov.isOpen(), true, 'overlay stays open past opened-timeout');
  assert.strictEqual(f.fallbacks().qs, 0, 'Quick Settings fallback must not fire');
  assert.strictEqual(f.calls.filter((c) => c.uri.endsWith('/closeByAppId')).length, 0, 'working overlay must not be closed');
});

test('overlay lifecycle: closed arriving before systemUIManager/launch resolves does not leave overlay stuck open', async (t) => {
  let resolveLaunch;
  let notifyLaunch;
  const launchStarted = new Promise((r) => { notifyLaunch = r; });
  const f = makeOverlayFixture(t, (uri) => {
    if (uri.endsWith('/launch')) {
      notifyLaunch();
      return new Promise((done) => { resolveLaunch = done; });
    }
    return Promise.resolve({ returnValue: true });
  });

  const opening = f.ov.open('');
  await launchStarted;
  await f.ov.event({ event: 'closed' });
  resolveLaunch({ returnValue: true });
  assert.strictEqual(await opening, true);
  assert.strictEqual(f.ov.isOpen(), false, 'overlay remains closed');

  await sleep(220);
  assert.strictEqual(f.fallbacks().qs, 0, 'closed overlay must not trigger fallback');
  assert.strictEqual(fs.readdirSync(f.framesIn).length, 0, 'no leaked frames directory');
});

test('overlay lifecycle: failed arriving before systemUIManager/launch resolves falls back once and stays closed', async (t) => {
  let resolveLaunch;
  let notifyLaunch;
  const launchStarted = new Promise((r) => { notifyLaunch = r; });
  const f = makeOverlayFixture(t, (uri) => {
    if (uri.endsWith('/launch')) {
      notifyLaunch();
      return new Promise((done) => { resolveLaunch = done; });
    }
    return Promise.resolve({ returnValue: true });
  });

  const opening = f.ov.open('');
  await launchStarted;
  await f.ov.event({ event: 'failed', error: 'qml load error' });
  resolveLaunch({ returnValue: true });
  assert.strictEqual(await opening, true);
  assert.strictEqual(f.ov.isOpen(), false, 'failed overlay stays closed');

  await sleep(220);
  assert.strictEqual(f.fallbacks().qs, 1, 'Quick Settings fallback fires exactly once');
});

test('overlay lifecycle: toggle-close where closed arrives before launch resolves cleans up cleanly', async (t) => {
  let launchCount = 0;
  let resolveSecond;
  let notifySecond;
  const secondStarted = new Promise((r) => { notifySecond = r; });
  const f = makeOverlayFixture(t, (uri) => {
    if (uri.endsWith('/launch')) {
      launchCount++;
      if (launchCount === 2) {
        notifySecond();
        return new Promise((done) => { resolveSecond = done; });
      }
    }
    return Promise.resolve({ returnValue: true });
  });

  // First open succeeds and reports opened.
  assert.strictEqual(await f.ov.open(''), true);
  await f.ov.event({ event: 'opened' });
  assert.strictEqual(f.ov.isOpen(), true);

  // Second Settings press toggles it closed, and panel reports closed before Luna replies.
  const closing = f.ov.open('');
  await secondStarted;
  await f.ov.event({ event: 'closed' });
  resolveSecond({ returnValue: true });
  assert.strictEqual(await closing, true);
  assert.strictEqual(f.ov.isOpen(), false, 'overlay must stay closed after toggle-close');

  await sleep(220);
  assert.strictEqual(f.fallbacks().qs, 0, 'toggle-close never falls back');
  assert.strictEqual(fs.readdirSync(f.framesIn).length, 0, 'no leaked frames directory');
});

test('overlay lifecycle: syncFrames restarts backdrop frames only once both highContrast and reduceTransparency are off', async (t) => {
  const f = makeOverlayFixture(t, () => Promise.resolve({ returnValue: true }));
  assert.strictEqual(await f.ov.open(''), true);
  await f.ov.event({ event: 'opened' });
  assert.strictEqual(f.ov.frameFile(), '', 'opened with reduceTransparency:true starts without frames');

  f.ov.syncFrames({ reduceTransparency: false, highContrast: true });
  assert.strictEqual(f.ov.frameFile(), '', 'highContrast:true keeps frames stopped');

  f.ov.syncFrames({ reduceTransparency: false, highContrast: false });
  assert.ok(/[\\/]frame\.png$/.test(f.ov.frameFile()), 'turning off both solid modes starts backdrop frames');
});
