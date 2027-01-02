/* The Control Center over other apps: the Settings key, with an app in front, opens it as a system
 * UI (systemUIManager/launch) with the controls' state; while it's open the service grabs frames of
 * the video for its glass; and it asks the service, over the API, to open what it can't. The real
 * service on the preview harness's stand-in webOS, with an app folder that has the QML. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { fileURLToPath } = require('url');
const { until, sleep, startService, jsonLines } = require('./helpers');

const ROOT = path.join(__dirname, '..');
const windows = process.platform === 'win32' && 'the TV\'s: file URLs of Unix paths, links and Unix modes'; /* a reason to skip */
let svc, port, token, dir;
const call = (...args) => svc.call(...args);

const lines = (file) => jsonLines(path.join(dir, file));
const lunaLog = () => lines('luna.log');
const calls = (uri) => lunaLog().filter((c) => c.uri === uri);
const SHOT = 'luna://com.webos.service.capture/executeOneShot', LAUNCH = 'luna://com.webos.service.systemUIManager/launch';
// the service's waits here (on the TV: longer): captures start GAP ms apart at most (on the TV: a third of
// a second); one gives no frame after GIVE_UP ms (3 s); RETRY are the waits while the video can't be
// captured (1.5, 3, then 5 s); luna gives up on a call after LUNA_MS (15 s); PicCap starts again AGAIN_MS
// after a close (2 s)
const GAP = 200, GIVE_UP = 400, RETRY = [250, 500, 750], LUNA_MS = 1000, AGAIN_MS = 300;

// the TV's captures asked for since `since`, in order: each one's method, file, and when it was asked
// for and answered (the stand-in's captures.log; none: not yet, or never)
function capturesSince(since) {
  const ends = new Map(lines('captures.log').map((c) => [c.path, c.end]));
  return calls(SHOT).filter((c) => c.t >= since).map((c) => ({ method: c.params.method, file: c.params.path, start: c.t, end: ends.get(c.params.path) }));
}
const videoSince = (since) => capturesSince(since).filter((c) => c.method === 'VIDEO');
// none asked for before the one before it had answered (one never answered: until luna gave up on it)
function oneAtATime(list) {
  for (let i = 1; i < list.length; i++) {
    const last = list[i - 1], free = last.end === undefined ? last.start + LUNA_MS : last.end;
    assert.ok(list[i].start >= free, `a ${list[i].method} capture asked for ${list[i].start - last.start} ms after a ${last.method} one that answered after ${free - last.start} ms`);
  }
}
const ask = async (after) => (await call('POST', '/api/overlay', { body: { event: 'frame', after } })).json;
const framesFolder = () => path.dirname(fileURLToPath(calls(LAUNCH).at(-1).params.params.frame));

test.before(async () => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-overlay-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix,youtube|YouTube');
  fs.copyFileSync(path.join(ROOT, 'docs/icon.png'), path.join(dir, 'netflix.png')); /* (the stand-in's apps have their icons here) */
  const app = path.join(dir, 'app'); /* the installed app folder, with the Control Center's QML */
  fs.mkdirSync(path.join(app, 'qml'), { recursive: true });
  for (const f of ['ControlCenter.qml', 'ControlCenterView.qml']) fs.copyFileSync(path.join(ROOT, 'native/qml', f), path.join(app, 'qml', f));
  fs.symlinkSync('qml', path.join(app, 'qml-old')); /* an older version's link */
  fs.mkdirSync(path.join(dir, 'frames')); /* where the frames' folders go (on the TV, /tmp) */
  svc = await startService(dir, {
    HOMEPLUS_APP_DIR: app,
    HOMEPLUS_FRAMES_DIR: path.join(dir, 'frames'),
    HOMEPLUS_PREVIEW_LUNA_LOG: path.join(dir, 'luna.log'),
    HOMEPLUS_PREVIEW_FOREGROUND: 'netflix', /* an app is in front */
    HOMEPLUS_PREVIEW_AMBIENT: '1', /* with PicCap, capturing */
    HOMEPLUS_PICCAP_PAUSED: path.join(dir, 'piccap-paused'),
    HOMEPLUS_PICCAP_AGAIN_MS: String(AGAIN_MS),
    HOMEPLUS_CAPTURE_RATE: String(1000 / GAP),
    HOMEPLUS_CAPTURE_TIMEOUT_MS: String(GIVE_UP),
    HOMEPLUS_CAPTURE_RETRY_MS: RETRY.join(),
    HOMEPLUS_LUNA_TIMEOUT_MS: String(LUNA_MS)
  });
  ({ port, token } = svc);
});

test.after(async () => {
  if (svc) await svc.stop();
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('overlay: the Settings key opens it over the app in front, with the controls, the API and the frames', { skip: windows }, async () => {
  const r = await call('POST', '/api/key', { body: { key: 'settings' } });
  assert.deepEqual(r.json, { opened: 'overlay' });
  const launch = calls('luna://com.webos.service.systemUIManager/launch').at(-1);
  assert.equal(launch.params.appId, 'com.github.pbalazaar.homeplus.cc');
  assert.equal(launch.params.windowType, '_WEBOS_SYSTEM_UI_TYPE_OVERLAY');
  const m = /^file:\/\/(.+)\/(qml-[0-9a-z]+)\/ControlCenter\.qml$/.exec(launch.params.main);
  assert.ok(m, `opened from a link named for the files' time: ${launch.params.main}`);
  assert.equal(fs.readlinkSync(path.join(m[1], m[2])), 'qml');
  assert.ok(!fs.existsSync(path.join(m[1], 'qml-old')), "an older version's link is gone");
  const p = launch.params.params;
  assert.ok(Array.isArray(p.state.controls) && p.state.controls.length, 'the controls on show');
  assert.equal(p.state.accessibilityPreset, 'standard');
  assert.equal(p.state.spoken, false, 'speech must be enabled explicitly');
  assert.equal(p.token, token, 'the API token: it can only reach the service over the API');
  assert.equal(p.port, port);
  const fm = new RegExp(`^file://${path.join(dir, 'frames')}/(homeplus-cc-[^/]+)/frame\\.png$`).exec(p.frame);
  assert.ok(fm, `a folder of its own for the frames, with a name nobody can guess: ${p.frame}`);
  const frames = path.join(dir, 'frames', fm[1]);
  await until(() => calls('luna://com.webos.service.capture/executeOneShot').length > 1, 3000, 'frames');
  const log = lunaLog(), grabs = log.filter((c) => c.uri === 'luna://com.webos.service.capture/executeOneShot');
  assert.equal(grabs[0].params.method, 'DISPLAY', 'first, the screen as it was: the glass\'s picture over an app with no video');
  assert.ok(log.indexOf(grabs[0]) < log.map((c) => c.uri).lastIndexOf('luna://com.webos.service.systemUIManager/launch'),
    'taken before the panel is opened over it');
  assert.equal(grabs[1].params.method, 'VIDEO', 'then the video only, not what is drawn over it');
  await until(() => fs.existsSync(path.join(frames, 'frame.png')), 3000, 'the frame file');
  assert.equal(fs.statSync(frames).mode & 0o777, 0o700, 'frames are what is on screen: root only');
  await call('POST', '/api/overlay', { body: { event: 'closed' } });
});

test('overlay: it asks for what it can\'t do itself, and nothing else', async () => {
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', target: 'network' }, auth: false })).status, 403, 'the token');
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', target: 'network' } })).status, 200);
  assert.deepEqual(calls('luna://com.webos.applicationManager/launch').at(-1).params,
    { id: 'com.webos.app.firstuse-overlay', params: { target: 'network' } }, "LG's network settings, as its Quick Settings open them");
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', target: 'settings' } })).status, 200);
  assert.deepEqual(calls('luna://com.webos.applicationManager/launch').at(-1).params, { id: 'com.github.pbalazaar.homeplus' });
  const r = await call('POST', '/api/overlay', { body: { event: 'open', app: 'com.example.anything' } });
  assert.equal(r.status, 500);
  assert.match(r.json.errorText, /not an app it offered/, 'only what it offered');
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', target: '../../etc' } })).status, 500);
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'whatever' } })).status, 500);
});

test('overlay: Settings: its pages over the API, and a row changed where the launcher keeps it', async () => {
  assert.equal((await call('POST', '/api/settings', { body: {}, auth: false })).status, 403, 'the token');
  assert.equal((await call('GET', '/api/settings')).status, 404, 'it asks with POST, as it asks for everything');
  const { json } = await call('POST', '/api/settings', { body: {} });
  assert.ok(json.pages.some((p) => p.id === 'accessibility'), 'the pages');
  try {
    const r = await call('POST', '/api/settings', { body: { row: 'clock', dir: 1 } });
    assert.equal(r.json.prefs.clock24, true, 'the answer has the prefs, for the panel to follow');
    assert.equal(r.json.pages.find((p) => p.id === 'general').rows.find((c) => c.id === 'clock').value, '24-Hour', 'and the pages as they are now');
    assert.equal((await call('GET', '/api/prefs')).json.clock24, true, 'kept where the launcher reads it');
  } finally {
    await call('POST', '/api/prefs', { body: { clock24: false } });
  }
  const bad = await call('POST', '/api/settings', { body: { row: 'nothing' } });
  assert.equal(bad.status, 500);
  assert.match(bad.json.errorText, /not a setting/);
});

test('overlay: Settings opens the Home button trial in Home+ without changing the key', async () => {
  const before = (await call('GET', '/api/home')).json.mode;
  const { json } = await call('POST', '/api/settings', { body: {} });
  const home = json.pages.find((p) => p.id === 'remote').rows[0];
  assert.deepEqual([home.id, home.kind, home.page], ['homeButton', 'home', 'homeButton']);
  const direct = await call('POST', '/api/settings', { body: { row: 'homeButton' } });
  assert.equal(direct.status, 500);
  assert.match(direct.json.errorText, /not a setting/);
  assert.equal((await call('GET', '/api/home')).json.mode, before);
});

test('overlay: a row that can\'t be done over an app opens Home+, and tells the launcher which page', async () => {
  for (const target of ['general', 'accounts', 'about', 'homeButton', 'remoteGuide', 'remoteAdvanced',
    'presets', 'textDisplay', 'focusSettings', 'motionSettings', 'remoteControls', 'audioHints']) {
    assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', target } })).status, 200);
    assert.deepEqual(calls('luna://com.webos.applicationManager/launch').at(-1).params, { id: 'com.github.pbalazaar.homeplus' });
    assert.ok((await call('GET', '/api/events')).json.events.includes(target), target);
  }
});

test('overlay: Recents: the apps you opened, the one in front first, each icon a file', { skip: windows }, async () => {
  const { json } = await call('POST', '/api/overlay', { body: { event: 'recents' } });
  assert.equal(json.front, 'netflix');
  assert.deepEqual(json.apps.map((a) => a.id), ['netflix', 'youtube'], 'most recent first');
  assert.equal(fileURLToPath(json.apps[0].icon), fs.realpathSync(path.join(dir, 'netflix.png')), 'a panel\'s Image can\'t send the token');
  assert.equal(json.apps[1].icon, '', 'one with no icon says so');
  assert.equal(json.apps[0].title, 'Netflix');
});

test('overlay: it may open the apps it offered: Recents, and LG\'s settings apps', async () => {
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', app: 'youtube' } })).status, 200);
  assert.deepEqual(calls('luna://com.webos.applicationManager/launch').at(-1).params, { id: 'youtube' });
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', app: 'com.palm.app.settings' } })).status, 200);
  assert.deepEqual(calls('luna://com.webos.applicationManager/launch').at(-1).params, { id: 'com.palm.app.settings' });
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', app: 'spotify' } })).status, 500, 'not one of the apps on this TV\'s list: not offered');
});

test('overlay: once it has closed, the frames stop and are deleted', async () => {
  await call('POST', '/api/key', { body: { key: 'settings' } });
  const frames = () => fs.readdirSync(path.join(dir, 'frames'));
  await until(() => frames().some((f) => fs.existsSync(path.join(dir, 'frames', f, 'frame.png'))), 3000, 'a frame');
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'closed' } })).status, 200);
  await until(() => frames().length === 0, 3000, 'the frames to go');
  const n = calls('luna://com.webos.service.capture/executeOneShot').length;
  await new Promise((done) => setTimeout(done, 800));
  assert.equal(calls('luna://com.webos.service.capture/executeOneShot').length, n, 'no more frames');
});

test('overlay: without its QML (an older package), the Settings key opens LG\'s Quick Settings', async () => {
  const qml = path.join(dir, 'app', 'qml');
  fs.renameSync(qml, qml + '.away');
  try {
    assert.deepEqual((await call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'quickSettings' });
    assert.deepEqual(calls('luna://com.webos.service.systemUIManager/launch').at(-1).params, { appId: 'com.webos.app.quicksettings' });
  } finally {
    fs.renameSync(qml + '.away', qml);
  }
});

test('overlay: the Input key opens it on its inputs alone; again, the open panel turns to them, with its frames', async () => {
  assert.deepEqual((await call('POST', '/api/key', { body: { key: 'input' } })).json, { opened: 'overlay' });
  const first = calls('luna://com.webos.service.systemUIManager/launch').at(-1).params;
  assert.equal(first.params.list, 'inputs');
  assert.ok(first.params.state.inputs.length, 'the inputs it offers');
  const frames = path.dirname(fileURLToPath(first.params.frame));
  assert.deepEqual((await call('POST', '/api/key', { body: { key: 'input' } })).json, { opened: 'overlay' });
  const again = calls('luna://com.webos.service.systemUIManager/launch').at(-1).params;
  assert.equal(again.appId, 'com.github.pbalazaar.homeplus.cc');
  assert.deepEqual(again.params, { again: 'input', port, token }, 'asked of the panel on screen: no new state, no new frames');
  assert.ok(fs.existsSync(frames), 'its frames go on');
  await call('POST', '/api/overlay', { body: { event: 'closed' } });
});

test('overlay: a player behind an AV receiver, picked from its inputs, opens on its port', async () => {
  await call('POST', '/api/key', { body: { key: 'input' } });
  const player = calls(LAUNCH).at(-1).params.params.state.inputs.find((i) => i.label === 'Blu-ray');
  try {
    assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', app: player.appId } })).status, 200);
    assert.deepEqual(calls('luna://com.webos.applicationManager/launch').at(-1).params,
      { id: 'com.webos.app.hdmi3', params: { id: 'uniqueId', value: '11', PhysicalAddress: '2300' } });
    assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', app: 'com.webos.app.hdmi3#12#2400' } })).status, 500, 'only one it offered');
  } finally {
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
  }
});

test('overlay: when it can\'t open, or fails to load, the Input key gives LG\'s Input picker', async () => {
  await call('POST', '/api/key', { body: { key: 'input' } });
  await call('POST', '/api/overlay', { body: { event: 'failed', error: 'a mistake in the QML' } });
  assert.deepEqual(calls('luna://com.webos.service.systemUIManager/launch').at(-1).params, { appId: 'com.webos.app.quickinputpicker' });
  const qml = path.join(dir, 'app', 'qml');
  fs.renameSync(qml, qml + '.away');
  try {
    assert.deepEqual((await call('POST', '/api/key', { body: { key: 'input' } })).json, { opened: 'inputPicker' });
    assert.deepEqual(calls('luna://com.webos.service.systemUIManager/launch').at(-1).params, { appId: 'com.webos.app.quickinputpicker' });
  } finally {
    fs.renameSync(qml + '.away', qml);
  }
});

test('overlay: accessibility preferences reach the panel and solid panels need no frames', async () => {
  const prefs = { reduceTransparency: true, largeText: 1, highContrast: true, strongFocus: true,
    holdMs: 1000, slowRepeat: true, pointerSpeed: -1, pointerOff: true, hideHints: true, accessibilityPreset: 'custom' };
  const defaults = { reduceTransparency: false, largeText: 0, highContrast: false, strongFocus: false,
    holdMs: 650, slowRepeat: false, pointerSpeed: 0, pointerOff: false, hideHints: false, accessibilityPreset: 'standard' };
  await call('POST', '/api/prefs', { body: prefs });
  try {
    const before = calls('luna://com.webos.service.capture/executeOneShot').length;
    await call('POST', '/api/key', { body: { key: 'settings' } });
    const launch = calls('luna://com.webos.service.systemUIManager/launch').at(-1);
    assert.equal(launch.params.params.frame, '', 'no frames to show');
    for (const key of Object.keys(prefs)) assert.equal(launch.params.params.state[key], prefs[key], key);
    await new Promise((done) => setTimeout(done, 700));
    assert.equal(calls('luna://com.webos.service.capture/executeOneShot').length, before, 'none taken');
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
  } finally {
    await call('POST', '/api/prefs', { body: defaults });
  }
});

test('overlay: Reduce Transparency turned off in its Settings starts the frames it opened without', async () => {
  await call('POST', '/api/prefs', { body: { reduceTransparency: true } });
  try {
    const before = calls(SHOT).length;
    await call('POST', '/api/key', { body: { key: 'settings' } });
    assert.equal(calls(LAUNCH).at(-1).params.params.frame, '', 'it opens with none');
    assert.equal((await call('POST', '/api/settings', { body: {} })).json.frame, '', 'and says so');
    const { frame } = (await call('POST', '/api/settings', { body: { row: 'reduceTransparency' } })).json;
    assert.ok(frame, 'the panel hears where they are');
    const file = fileURLToPath(frame);
    await until(() => fs.existsSync(file), 3000, 'a frame');
    assert.ok(calls(SHOT).slice(before).every((c) => c.params.method === 'VIDEO'), 'of the video: the screen would be of the panel');
    assert.equal((await call('POST', '/api/settings', { body: {} })).json.frame, frame, 'the same ones from then on');
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
    await until(() => !fs.existsSync(path.dirname(file)), 3000, 'the frames to go');
    assert.equal((await call('POST', '/api/settings', { body: {} })).json.frame, '', 'closed: none');
  } finally {
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
    await call('POST', '/api/prefs', { body: { reduceTransparency: false } });
  }
});

test('overlay: Reduce Transparency turned off with no panel open starts nothing', async () => {
  const before = calls(SHOT).length;
  await call('POST', '/api/prefs', { body: { reduceTransparency: false } });
  await sleep(GAP + 100);
  assert.equal(calls(SHOT).length, before);
  assert.deepEqual(fs.readdirSync(path.join(dir, 'frames')), []);
});

// opens it with the stand-in TV's capture giving `what` ({DISPLAY, VIDEO}: see harness.js); its frames'
// folder, once it has taken the screen and asked for the video twice (the first answer dealt with)
async function openWith(what) {
  fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify(what));
  const grabs = () => calls('luna://com.webos.service.capture/executeOneShot').length, before = grabs();
  assert.deepEqual((await call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
  await call('POST', '/api/overlay', { body: { event: 'opened' } });
  await until(() => grabs() >= before + 3, 5000, 'the screen, then the video twice');
  return path.dirname(fileURLToPath(calls('luna://com.webos.service.systemUIManager/launch').at(-1).params.params.frame));
}
// closed, and once its frames' folder has gone (what the TV was taking has come), the stand-in TV's defaults
async function close() {
  await call('POST', '/api/overlay', { body: { event: 'closed' } });
  await until(() => fs.readdirSync(path.join(dir, 'frames')).length === 0, LUNA_MS + 3000, 'the frames to go');
  fs.rmSync(path.join(dir, 'capture.json'), { force: true });
}

test('overlay: video the TV can\'t capture gives the glass no picture (it\'s clear), not a black one', async () => {
  /* PicCap has the TV's one video capture: none of the video, and the screen's is black where it plays */
  try {
    const frames = await openWith({ DISPLAY: 'black', VIDEO: 'busy' });
    assert.deepEqual(fs.readdirSync(frames), [], 'no frame, and nothing left over');
  } finally {
    await close();
  }
});

test('overlay: over an app with no video, the screen as it opened stays the glass\'s picture', async () => {
  try {
    const frames = await openWith({ VIDEO: 'busy' });
    assert.deepEqual(fs.readdirSync(frames), ['frame.png']);
  } finally {
    await close();
  }
});

test('overlay: once the video goes black (or can\'t be captured), its last frame goes', async () => {
  try {
    const frames = await openWith({});
    assert.ok(fs.existsSync(path.join(frames, 'frame.png')), 'a frame of the video');
    fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'black' }));
    await until(() => !fs.existsSync(path.join(frames, 'frame.png')), 3000, 'the frame to go');
  } finally {
    await close();
  }
});

test('overlay: over video PicCap is capturing, its glass is clear, and PicCap is left alone', async () => {
  assert.equal((await call('GET', '/api/home')).json.piccap, true, 'Settings offers Blur Over Video');
  try {
    const frames = await openWith({ DISPLAY: 'piccap', VIDEO: 'piccap' });
    assert.deepEqual(fs.readdirSync(frames), []);
    assert.equal(calls('luna://org.webosbrew.piccap.service/stop').length, 0);
  } finally {
    await close();
  }
});

test('overlay: Blur Over Video pauses PicCap while it\'s open, for frames of the video, then starts it again', async () => {
  await call('POST', '/api/prefs', { body: { ccBlurVideo: true } });
  try {
    const frames = await openWith({ DISPLAY: 'piccap', VIDEO: 'piccap' });
    assert.equal(calls('luna://org.webosbrew.piccap.service/stop').length, 1, 'paused');
    await until(() => fs.existsSync(path.join(frames, 'frame.png')), 3000, 'a frame of the video');
    const started = calls('luna://org.webosbrew.piccap.service/start').length;
    await close();
    await until(() => calls('luna://org.webosbrew.piccap.service/start').length > started, 3000, 'PicCap to start again');
  } finally {
    await call('POST', '/api/prefs', { body: { ccBlurVideo: false } });
  }
});

test('overlay: Blur Over Video changed while it\'s open applies at once, and back', async () => {
  const piccap = (what) => calls(`luna://org.webosbrew.piccap.service/${what}`).length;
  const stops = piccap('stop'), starts = piccap('start');
  try {
    const frames = await openWith({ DISPLAY: 'piccap', VIDEO: 'piccap' });
    assert.equal(piccap('stop'), stops, 'off: PicCap is left alone');
    await call('POST', '/api/prefs', { body: { ccBlurVideo: true } });
    await until(() => piccap('stop') === stops + 1, 2000, 'PicCap to pause');
    await until(() => fs.existsSync(path.join(frames, 'frame.png')), 3000, 'a frame of the video');
    await call('POST', '/api/prefs', { body: { ccBlurVideo: false } });
    await until(() => piccap('start') === starts + 1, 3000, 'PicCap to start again');
  } finally {
    await close();
    await call('POST', '/api/prefs', { body: { ccBlurVideo: false } });
  }
});

test('overlay: the panel asks for the next frame, and the answer comes when it\'s taken', async () => {
  try {
    const frames = await openWith({ VIDEO: 'moving' });
    const first = (await call('POST', '/api/overlay', { body: { event: 'frame', after: 0 } })).json;
    assert.equal(first.picture, true, 'a picture already');
    const asked = Date.now();
    const next = (await call('POST', '/api/overlay', { body: { event: 'frame', after: first.n } })).json;
    assert.ok(next.n > first.n && next.picture, `a newer one: ${JSON.stringify(next)}`);
    assert.ok(Date.now() - asked < 1500, 'as soon as it was taken');
    assert.ok(fs.existsSync(path.join(frames, 'frame.png')));
    fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'black' }));
    let r = next;
    for (let i = 0; i < 5 && r.picture; i++) r = (await call('POST', '/api/overlay', { body: { event: 'frame', after: r.n } })).json;
    assert.equal(r.picture, false, 'the video went black: no picture (clear glass)');
  } finally {
    await close();
  }
});

// ---- What it asks of the TV's capture: one at a time, so many a second at most, a picture once, less
// often while there's none; and PicCap's pause from one opening to the next.

// how soon something comes, by the clock, as the best of up to three goes (till one is under limit): a
// stall on a busy machine can only make it later, so it's only too late if it's too late every time
async function soonest(limit, go) {
  let ms = Infinity;
  for (let i = 0; i < 3 && ms >= limit; i++) ms = Math.min(ms, await go());
  return ms;
}

test('overlay: one capture at a time, across a close and a quick reopen; no snapshot once the panel is asked for', async () => {
  fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'moving', ms: { DISPLAY: 100, VIDEO: GAP - 20 } }));
  const since = Date.now();
  let asked = -1; /* the reopened panel asked for: where, in the luna log */
  try {
    await call('POST', '/api/key', { body: { key: 'settings' } });
    await until(() => videoSince(since).length >= 2 && videoSince(since).at(-1).end === undefined, 3000, 'a frame of the video on its way');
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
    const again = Date.now();
    assert.deepEqual((await call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    asked = lunaLog().map((c) => c.uri).lastIndexOf(LAUNCH);
    await until(() => videoSince(again).filter((c) => c.end).length >= 2, 3000, 'the new one\'s frames');
  } finally {
    await close();
  }
  const all = capturesSince(since);
  assert.equal(new Set(all.map((c) => c.file)).size, all.length, 'each capture has a file of its own');
  oneAtATime(all);
  assert.ok(!lunaLog().slice(asked).some((c) => c.uri === SHOT && c.params.method === 'DISPLAY'),
    'the screen isn\'t taken once the panel has been asked for (it would be of the panel)');
});

test('overlay: so many frames a second at most (three on the TV), each counted from when the last capture started', async () => {
  fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'moving', ms: { VIDEO: 130 } }));
  const since = Date.now();
  try {
    await call('POST', '/api/key', { body: { key: 'settings' } });
    await call('POST', '/api/overlay', { body: { event: 'opened' } });
    await until(() => videoSince(since).filter((c) => c.end).length >= 6, 5000, 'six frames of the video');
  } finally {
    await close();
  }
  const all = capturesSince(since), gaps = all.slice(1).map((c, i) => c.start - all[i].start).sort((a, b) => a - b);
  assert.ok(gaps[0] >= GAP - 5, `none sooner than ${GAP} ms after the last one started: ${gaps}`);
  assert.ok(gaps[gaps.length >> 1] < GAP + 65, `nor ${GAP} ms after the last one answered (130 ms on): ${gaps}`);
});

test('overlay: a frame the same as the one on show isn\'t sent again (a still screen, a paused video); a new one is', async () => {
  const since = Date.now();
  try {
    const frames = await openWith({}); /* the same picture each time: the screen's, then the video's */
    await until(() => videoSince(since).filter((c) => c.end).length >= 2, 3000, 'two frames of the video');
    const still = await ask(0), file = fs.statSync(path.join(frames, 'frame.png')).ino;
    assert.equal(still.picture, true);
    await until(() => videoSince(since).filter((c) => c.end).length >= 4, 3000, 'two more');
    assert.equal((await ask(0)).n, still.n, 'no new frame: the panel isn\'t woken for the same picture');
    assert.equal(fs.statSync(path.join(frames, 'frame.png')).ino, file, 'nor is the frame written again');
    fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'moving' }));
    const next = await ask(still.n);
    assert.ok(next.n === still.n + 1 && next.picture, `a new picture is: ${JSON.stringify(next)}`);
  } finally {
    await close();
  }
});

test('overlay: a capture that comes after it was given up on isn\'t shown, its file goes, and the next waits for it', async () => {
  fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'moving', ms: { VIDEO: GIVE_UP + RETRY[0] + 150 } })); /* (later than the next try would be) */
  const since = Date.now();
  try {
    await call('POST', '/api/key', { body: { key: 'settings' } });
    await call('POST', '/api/overlay', { body: { event: 'opened' } });
    const frames = framesFolder(), opened = await ask(0);
    assert.equal(opened.picture, true, 'the screen as it opened');
    await until(() => videoSince(since).length >= 2, 4000, 'a frame that came too late, and the next asked for');
    assert.equal((await ask(0)).n, opened.n, 'it isn\'t shown');
    await until(() => fs.readdirSync(frames).join() === 'frame.png', 1000, 'what came too late to be deleted');
    oneAtATime(capturesSince(since)); /* the next was asked for once the one given up on had come */
    // closed while the TV still takes one that was given up on: the folder goes once that has come, and stays gone
    await until(() => Date.now() - videoSince(since).at(-1).start > GIVE_UP + 100, 2000, 'the next one given up on');
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
    await until(() => !fs.existsSync(frames), 3000, 'its folder to go');
    assert.ok(videoSince(since).at(-1).end, 'not before what was being taken into it had come');
    await sleep(300);
    assert.ok(!fs.existsSync(frames), 'nor made again');
  } finally {
    await close();
  }
});

test('overlay: closed while it waits to try again, it stops at once: opened again, its frames come straight away', async () => {
  const first = await soonest(GAP + 300, async () => {
    fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'busy' }));
    const since = Date.now();
    try {
      await call('POST', '/api/key', { body: { key: 'settings' } });
      await call('POST', '/api/overlay', { body: { event: 'opened' } });
      await until(() => videoSince(since).length >= 3, 4000, `three tries (then it waits ${RETRY[2]} ms)`);
      fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'moving' }));
      await call('POST', '/api/overlay', { body: { event: 'closed' } });
      const again = Date.now();
      assert.deepEqual((await call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
      await call('POST', '/api/overlay', { body: { event: 'opened' } });
      await until(() => videoSince(again).length >= 1, 3000, 'a frame of the video for the new one');
      return videoSince(again)[0].start - again;
    } finally {
      await close();
    }
  });
  assert.ok(first < GAP + 300, `the new one's first frame came ${first} ms after it opened, not after the last one's wait`);
});

test('overlay: a frame that comes after it has closed isn\'t shown, and its folder isn\'t made again', async () => {
  fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'moving', ms: { VIDEO: 300 } }));
  const since = Date.now();
  try {
    await call('POST', '/api/key', { body: { key: 'settings' } });
    const frames = framesFolder();
    await until(() => videoSince(since).length >= 2 && videoSince(since).at(-1).end === undefined, 3000, 'a frame of the video on its way');
    const before = await ask(0);
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
    const closed = Date.now();
    await until(() => !fs.existsSync(frames), 3000, 'its folder to go');
    assert.ok(videoSince(since).at(-1).end >= closed, 'the frame on its way came after it closed');
    assert.deepEqual(await ask(0), { returnValue: true, n: before.n + 1, picture: false }, 'only the close (no picture): the frame isn\'t shown');
    await sleep(400);
    assert.ok(!fs.existsSync(frames), 'nothing made it again');
  } finally {
    await close();
  }
});

test('overlay: a capture the TV never answers holds the next one back only as long as luna waits for it', async () => {
  const held = await soonest(LUNA_MS + 500, async () => {
    fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'never' }));
    const since = Date.now();
    try {
      await call('POST', '/api/key', { body: { key: 'settings' } });
      await call('POST', '/api/overlay', { body: { event: 'opened' } });
      await until(() => videoSince(since).length >= 1, 3000, 'a frame of the video asked for');
      fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'moving' }));
      const n = (await ask(0)).n;
      await until(async () => (await ask(0)).n > n, LUNA_MS + 3000, 'frames again');
      const [hung, next] = videoSince(since);
      assert.ok(next.start - hung.start >= LUNA_MS - 20, `the next one waited for it: ${next.start - hung.start} ms`);
      return next.start - hung.start;
    } finally {
      await close();
    }
  });
  assert.ok(held < LUNA_MS + 500, `but no longer: ${held} ms`);
});

test('overlay: while the video can\'t be captured it\'s asked for less and less often, and a picture starts that over', async () => {
  const gaps = (list) => list.slice(1).map((c, i) => c.start - list[i].start);
  let waits, first;
  const over = await soonest(200, async () => { /* the most a wait ran over */
    fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'busy' }));
    const since = Date.now();
    try {
      await call('POST', '/api/key', { body: { key: 'settings' } });
      await call('POST', '/api/overlay', { body: { event: 'opened' } });
      await until(() => videoSince(since).length >= 3, 4000, 'three tries');
      waits = gaps(videoSince(since));
      for (const [i, ms] of RETRY.slice(0, 2).entries()) assert.ok(waits[i] >= ms - 5, `waits of ${RETRY}: ${waits}`);
      fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({})); /* a picture */
      const tries = videoSince(since).length;
      await until(() => videoSince(since).filter((c) => c.end).length > tries, 3000, 'a picture');
      fs.writeFileSync(path.join(dir, 'capture.json'), JSON.stringify({ VIDEO: 'busy' }));
      const again = Date.now();
      await until(() => videoSince(again).length >= 2, 3000, 'two more tries');
      [first] = gaps(videoSince(again));
      return Math.max(waits[0] - RETRY[0], waits[1] - RETRY[1], first - RETRY[0]);
    } finally {
      await close();
    }
  });
  assert.ok(over < 200, `waits of ${RETRY}: ${waits}, and the first wait again: ${first}`);
});

test('overlay: Blur Over Video, closed and opened again at once: PicCap stays paused, then starts again once', async () => {
  const piccap = (what) => calls(`luna://org.webosbrew.piccap.service/${what}`).length;
  const stops = piccap('stop'), starts = piccap('start');
  await call('POST', '/api/prefs', { body: { ccBlurVideo: true } });
  try {
    await openWith({ DISPLAY: 'piccap', VIDEO: 'black' }); /* paused, but the video still can't be captured: it waits between tries */
    assert.equal(piccap('stop'), stops + 1, 'paused');
    await call('POST', '/api/overlay', { body: { event: 'closed' } });
    assert.deepEqual((await call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    await sleep(AGAIN_MS + 400); /* (PicCap would start again AGAIN_MS after the first one closed) */
    assert.equal(piccap('start'), starts, 'not started again under the new one');
    assert.equal(piccap('stop'), stops + 1, 'nor stopped again: it stayed paused');
  } finally {
    await close();
    await call('POST', '/api/prefs', { body: { ccBlurVideo: false } });
  }
  await until(() => piccap('start') > starts, 3000, 'PicCap to start again after the last close');
  await sleep(AGAIN_MS + 300);
  assert.equal(piccap('start'), starts + 1, 'once');
});

// ---- Overlay silent-failure timeout & recovery, and Home Chooser close-before-launch

async function startIsolatedOverlay(extraEnv = {}, { withHomeChooser = false } = {}) {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-overlay-guard-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix,youtube|YouTube');
  const appsDir = path.join(d, 'apps');
  const app = path.join(appsDir, 'com.github.pbalazaar.homeplus');
  fs.mkdirSync(path.join(app, 'qml'), { recursive: true });
  for (const f of ['ControlCenter.qml', 'ControlCenterView.qml']) fs.copyFileSync(path.join(ROOT, 'native/qml', f), path.join(app, 'qml', f));
  if (withHomeChooser) {
    const hcDir = path.join(appsDir, 'org.webosbrew.homechooser');
    fs.mkdirSync(hcDir, { recursive: true });
    fs.writeFileSync(path.join(hcDir, 'appinfo.json'), JSON.stringify({ id: 'org.webosbrew.homechooser', title: 'Home Chooser' }));
  }
  const framesRoot = path.join(d, 'frames');
  fs.mkdirSync(framesRoot);
  const lunaFile = path.join(d, 'luna.log');
  const s = await startService(d, Object.assign({
    HOMEPLUS_APP_DIR: app,
    HOMEPLUS_FRAMES_DIR: framesRoot,
    HOMEPLUS_PREVIEW_LUNA_LOG: lunaFile,
    HOMEPLUS_PREVIEW_FOREGROUND: 'netflix',
    HOMEPLUS_CAPTURE_RATE: '10',
    HOMEPLUS_OVERLAY_OPENED_TIMEOUT_MS: '300',
    HOMEPLUS_HOME_CHOOSER_CLOSE_MS: '450',
    HOMEPLUS_HOME_CHOOSER_EXIT_DELAY_MS: '30'
  }, extraEnv));
  const readLuna = () => jsonLines(lunaFile);
  return {
    d, appsDir, framesRoot, s, readLuna,
    calls: (uri) => readLuna().filter((c) => c.uri === uri),
    async stop() {
      await s.stop();
      fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
    }
  };
}

test('overlay: silent launch failure (never reports opened) resets state, cleans frames and falls back to Quick Settings / Input picker', { skip: windows }, async () => {
  const t = await startIsolatedOverlay();
  try {
    // 1. Settings key: never sends event: 'opened' -> times out, stops capture, cleans framesDir, closes overlay, launches Quick Settings
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    await until(() => t.calls(LAUNCH).some((c) => c.params.appId === 'com.webos.app.quicksettings'), 2000, 'Quick Settings fallback');
    await until(() => fs.readdirSync(t.framesRoot).length === 0, 2000, 'frames folder cleaned up');
    assert.equal((await t.s.call('POST', '/api/settings', { body: {} })).json.frame, '', 'overlayOpen reset');
    assert.ok(t.calls('luna://com.webos.service.systemUIManager/closeByAppId').some((c) => c.params.appId === 'com.github.pbalazaar.homeplus.cc'), 'stale overlay closed');
    const shotsAfterSettings = t.calls(SHOT).length;
    await sleep(350);
    assert.equal(t.calls(SHOT).length, shotsAfterSettings, 'captureFrames stopped');

    // 2. Input key: never sends event: 'opened' -> times out, cleans framesDir, launches Input picker
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'input' } })).json, { opened: 'overlay' });
    await until(() => t.calls(LAUNCH).some((c) => c.params.appId === 'com.webos.app.quickinputpicker'), 2000, 'Input picker fallback');
    await until(() => fs.readdirSync(t.framesRoot).length === 0, 2000, 'input frames folder cleaned up');

    // 3. Normal open (reports event: 'opened' promptly): cancels timeout, no fallback launched
    const qsBefore = t.calls(LAUNCH).filter((c) => c.params.appId === 'com.webos.app.quicksettings').length;
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    assert.equal((await t.s.call('POST', '/api/overlay', { body: { event: 'opened' } })).status, 200);
    await sleep(450);
    assert.equal(t.calls(LAUNCH).filter((c) => c.params.appId === 'com.webos.app.quicksettings').length, qsBefore, 'no fallback after opened');
    assert.ok((await t.s.call('POST', '/api/settings', { body: {} })).json.frame, 'overlay remains open');

    // 4. Toggle-close (pressing Settings again while already shown) does not trigger Quick Settings fallback
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    await sleep(450);
    assert.equal(t.calls(LAUNCH).filter((c) => c.params.appId === 'com.webos.app.quicksettings').length, qsBefore, 'toggle-close never falls back');
    await t.s.call('POST', '/api/overlay', { body: { event: 'closed' } });
    await until(() => fs.readdirSync(t.framesRoot).length === 0, 2000, 'frames folder cleaned after close');

    // 5. Explicit event: 'failed' before timeout triggers fallback once (no double-fallback)
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    assert.equal((await t.s.call('POST', '/api/overlay', { body: { event: 'failed', error: 'qml error' } })).status, 200);
    await sleep(450);
    assert.equal(t.calls(LAUNCH).filter((c) => c.params.appId === 'com.webos.app.quicksettings').length, qsBefore + 1, 'fallback launched once');
  } finally {
    await t.stop();
  }
});

// The state takes as long as the slowest thing the TV is asked; the panel doesn't wait for it but the first time.
test('overlay: it opens at once with the last state known, and has the TV\'s own as the answer to its "opened"', { skip: windows }, async () => {
  const SLOW = 1200;
  const t = await startIsolatedOverlay({ HOMEPLUS_PREVIEW_LUNA_SLOW: `connectionmanager/getStatus=${SLOW}`, HOMEPLUS_OVERLAY_OPENED_TIMEOUT_MS: '5000' });
  const event = async (body) => (await t.s.call('POST', '/api/overlay', { body })).json;
  const press = async (key) => {
    const from = Date.now();
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key } })).json, { opened: 'overlay' });
    return Date.now() - from;
  };
  try {
    assert.ok(await press('settings') >= SLOW, 'the first time there\'s none known: it waits for the TV');
    assert.deepEqual(await event({ event: 'opened' }), { returnValue: true }, 'and has nothing newer to be told');
    const first = t.calls(LAUNCH).at(-1).params.params.state;
    await event({ event: 'closed' });

    assert.ok(await press('settings') < SLOW, 'then it opens before the TV has answered');
    const second = t.calls(LAUNCH).at(-1).params.params.state;
    assert.deepEqual(second.controls, first.controls, 'with the controls as they were');
    const told = await event({ event: 'opened' });
    assert.deepEqual(told.state.controls, first.controls, 'and the TV\'s own come as soon as they\'re in');
    assert.ok(told.state.inputs.length && told.state.catalog.length, 'a whole state');

    // a control's new value is the answer, before the rest of the state is asked for again
    const from = Date.now();
    const ran = (await t.s.call('POST', '/api/control', { body: { action: 'run', value: 'eyeComfort', quick: true } })).json;
    assert.ok(Date.now() - from < SLOW, 'at once');
    const eye = (state) => state.controls.find((c) => c.id === 'eyeComfort').value;
    assert.equal(ran.quick, true, 'it says that the TV wasn\'t asked since');
    assert.notEqual(eye(ran), eye(first), 'with the change');
    assert.equal(eye((await t.s.call('POST', '/api/control', { body: { action: 'state' } })).json), eye(ran), 'which is what the TV says too');
    assert.equal((await t.s.call('POST', '/api/control', { body: { action: 'run', value: 'eyeComfort' } })).json.quick, undefined, 'not asked to be quick, it waits');

    // closed before the TV answered: its "opened" is answered all the same, with nothing
    await event({ event: 'closed' });
    await press('input');
    const waiting = event({ event: 'opened' });
    await sleep(100);
    await event({ event: 'closed' });
    assert.deepEqual(await waiting, { returnValue: true }, 'an answer it no longer needs doesn\'t keep it waiting');
  } finally {
    await t.stop();
  }
});

test('overlay: the Settings key again only asks the panel on show to close; gone unnoticed, it\'s opened anew', { skip: windows }, async () => {
  const t = await startIsolatedOverlay();
  const press = async () => assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
  const event = (body) => t.s.call('POST', '/api/overlay', { body });
  const ours = () => t.calls(LAUNCH).filter((c) => c.params.appId === 'com.github.pbalazaar.homeplus.cc');
  try {
    await press();
    await event({ event: 'opened' });
    await until(() => t.calls('luna://com.webos.service.eim/getAllInputStatus').length, 2000, 'the state');
    const folders = fs.readdirSync(t.framesRoot), status = t.calls('luna://com.webos.service.connectionmanager/getStatus').length;
    await press();
    assert.deepEqual(ours().at(-1).params.params, { again: 'settings', port: t.s.port, token: t.s.token }, 'no state, and no frames of its own');
    assert.deepEqual(fs.readdirSync(t.framesRoot), folders, 'its frames go on until it has closed');
    assert.equal(t.calls('luna://com.webos.service.connectionmanager/getStatus').length, status, 'the TV isn\'t asked');
    await event({ event: 'closed' });
    await sleep(250);
    assert.equal(ours().length, 2, 'closed, and that\'s all');

    await press();
    await event({ event: 'opened' });
    await press();
    await event({ event: 'closed', gone: true }); /* the window had no panel: it went without a word */
    await until(() => ours().length === 5, 2000, 'a new panel');
    assert.ok(ours().at(-1).params.params.state.controls.length, 'with its state');
  } finally {
    await t.stop();
  }
});

test('overlay: Home Chooser Home Button defers launch until overlay sends closed, with safety fallback timer', { skip: windows }, async () => {
  const HC = 'org.webosbrew.homechooser';
  const HP = 'com.github.pbalazaar.homeplus';
  const t = await startIsolatedOverlay({ HOMEPLUS_OVERLAY_OPENED_TIMEOUT_MS: '5000' }, { withHomeChooser: true });
  const hcLaunches = () => t.calls('luna://com.webos.applicationManager/launch').filter((c) => c.params && c.params.id === HC);
  try {
    // 1. Trigger Home Button inside open overlay -> deferred until event: 'closed'
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    await t.s.call('POST', '/api/overlay', { body: { event: 'opened' } });
    const act = await t.s.call('POST', '/api/settings', { body: { row: 'homeButton', dir: 1 } });
    assert.equal(act.status, 200);
    assert.equal(hcLaunches().length, 0, 'not launched while overlay is still open');
    await sleep(120);
    assert.equal(hcLaunches().length, 0, 'still deferred while waiting for closed event');

    // Panel sends event: 'closed' (and a duplicate closed): launches Home Chooser once after exit delay
    assert.equal((await t.s.call('POST', '/api/overlay', { body: { event: 'closed' } })).status, 200);
    assert.equal((await t.s.call('POST', '/api/overlay', { body: { event: 'closed' } })).status, 200);
    await until(() => hcLaunches().length === 1, 2000, 'Home Chooser launched after overlay closed');
    assert.deepEqual(hcLaunches()[0].params, { id: HC, params: { request: HP } });
    await sleep(150);
    assert.equal(hcLaunches().length, 1, 'launched only once');

    // 2. If event: 'closed' is missed, safety timer closes overlay and still launches Home Chooser
    assert.deepEqual((await t.s.call('POST', '/api/key', { body: { key: 'settings' } })).json, { opened: 'overlay' });
    await t.s.call('POST', '/api/overlay', { body: { event: 'opened' } });
    assert.equal((await t.s.call('POST', '/api/settings', { body: { row: 'homeButton', dir: 1 } })).status, 200);
    assert.equal(hcLaunches().length, 1, 'still deferred initially');
    await until(() => hcLaunches().length === 2, 2000, 'safety timer fires Home Chooser');
    assert.equal((await t.s.call('POST', '/api/settings', { body: {} })).json.frame, '', 'overlay closed by safety timer');
  } finally {
    await t.stop();
  }
});

test('overlay: its files are read ahead once Home+ says that nobody\'s at the remote', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-ahead-')), hook = path.join(d, 'lginputhook'), log = path.join(d, 'luna.log');
  const HOME = 'com.github.pbalazaar.homeplus';
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  fs.mkdirSync(path.join(d, 'app', 'qml'), { recursive: true });
  for (const f of ['ControlCenter.qml', 'ControlCenterView.qml']) fs.copyFileSync(path.join(ROOT, 'native/qml', f), path.join(d, 'app', 'qml', f));
  fs.mkdirSync(hook); /* the Settings key is Home+'s */
  fs.writeFileSync(path.join(hook, 'keybinds.json'), JSON.stringify({ 139: { action: 'exec', command: `sh ${path.join(hook, 'homeplus-settings.sh')}` } }));
  const t = await startService(d, { HOMEPLUS_APP_DIR: path.join(d, 'app'), HOMEPLUS_INPUTHOOK_BINDS: path.join(hook, 'keybinds.json'),
    HOMEPLUS_PREVIEW_LUNA_LOG: log, HOMEPLUS_PRELOAD_MS: '1500',
    HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({ getForegroundAppInfo: [[0, { appId: 'netflix' }], [2500, { appId: HOME }]] }) });
  const read = () => jsonLines(log).filter((c) => c.uri === LAUNCH && c.params.params.preload);
  const event = async (name) => { /* the launcher's own poll, until it hears that */
    for (let i = 0; i < 20; i++) if ((await t.call('GET', '/api/events?wait=1')).json.events.includes(name)) return true;
    return false;
  };
  try {
    assert.ok(await event('rest'), 'asked as Home+ comes to the front');
    assert.ok(jsonLines(log).some((c) => c.said && c.said.appId === HOME), 'not while another app is');
    assert.equal(read().length, 0, 'and waited for');
    assert.deepEqual((await t.call('POST', '/api/overlay', { body: { event: 'rest' } })).json, { returnValue: true });
    await until(() => read().length, 3000, 'the files to be read');
    await t.call('POST', '/api/overlay', { body: { event: 'rest' } });
    await sleep(200);
    assert.equal(read().length, 1, 'once');
  } finally {
    await t.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

// webOS 26 runs no QML of ours: there the panel is a page of the service's in a small app's window (PANEL), which the service installs
const PANEL = 'com.github.pbalazaar.homeplus.panel', SAM = 'luna://com.webos.applicationManager', INSTALL = 'luna://com.webos.appInstallService/dev/install';
async function webos26(run, { panel = true, env = {} } = {}) {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-webos26-')), log = path.join(d, 'luna.log'), app = path.join(d, 'apps', 'home');
  fs.writeFileSync(path.join(d, 'apps.txt'), `netflix|Netflix,${PANEL}|Panel`);
  fs.writeFileSync(path.join(d, 'starfish-release'), 'Rockhopper release 11.2.0-3713 (x)');
  fs.cpSync(path.join(ROOT, 'native/qml'), path.join(app, 'qml'), { recursive: true });
  fs.cpSync(path.join(ROOT, 'native/assets/fonts'), path.join(app, 'assets/fonts'), { recursive: true });
  fs.cpSync(path.join(ROOT, 'native/panel/panel.html'), path.join(app, 'panel/panel.html'));
  fs.writeFileSync(path.join(app, 'panel.ipk'), '');
  fs.mkdirSync(path.join(d, 'lginputhook'));
  if (panel) fs.cpSync(path.join(ROOT, 'native/panel/app'), path.join(d, 'apps', PANEL), { recursive: true });
  const s = await startService(d, { HOMEPLUS_APP_DIR: app, HOMEPLUS_STARFISH_RELEASE: path.join(d, 'starfish-release'),
    HOMEPLUS_INPUTHOOK_BINDS: path.join(d, 'lginputhook', 'keybinds.json'), HOMEPLUS_PREVIEW_FOREGROUND: 'netflix', HOMEPLUS_PREVIEW_LUNA_LOG: log, ...env });
  const asked = (uri) => jsonLines(log).filter((c) => c.uri === uri).map((c) => c.params);
  const key = async (name) => (await s.call('POST', '/api/key', { body: { key: name } })).json;
  const event = async (body) => (await s.call('POST', '/api/overlay', { body })).json;
  try {
    await run({ s, asked, key, event, dir: d, said: () => fs.readFileSync(path.join(d, 'service.log'), 'utf8') });
    assert.equal(asked(LAUNCH).length + asked(SHOT).length, 0, 'nothing of LG\'s system UI manager, and no frames');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
}

test('overlay: on webOS 26, both keys open LG\'s own panels at once, as apps, until the panel\'s window is installed', () => webos26(async ({ asked, key }) => {
  for (const [name, opened, id] of [['settings', 'quickSettings', 'com.webos.app.quicksettings'], ['input', 'inputPicker', 'com.webos.app.quickinputpicker']]) {
    assert.deepEqual(await key(name), { opened });
    assert.deepEqual(asked(`${SAM}/launch`).at(-1), { id });
  }
  assert.equal(asked(INSTALL).length, 1, 'asked for once, not with every key');
  assert.match(asked(INSTALL)[0].ipkUrl, /\/panel\.ipk$/);
}, { panel: false }));

test('overlay: on webOS 26, a key opens the panel in its app\'s window, again closes it or turns it to the inputs, and it says what it does', () => webos26(async ({ s, asked, key, event }) => {
  assert.deepEqual(await key('settings'), { opened: 'overlay' });
  const { id, params } = asked(`${SAM}/launch`).at(-1);
  assert.equal(id, PANEL);
  assert.ok(params.state.controls.length, 'with the controls');
  assert.deepEqual([params.port, params.token, params.list, params.frame], [s.port, s.token, '', '']);
  assert.ok((await event({ event: 'opened' })).returnValue);
  assert.deepEqual(await key('input'), { opened: 'overlay' });
  assert.equal(asked(`${SAM}/launch`).at(-1).params.again, 'input');
  await key('settings');
  assert.equal(asked(`${SAM}/launch`).at(-1).params.again, 'settings');
  await event({ event: 'closed' });
  await until(() => asked(`${SAM}/closeByAppId`).some((p) => p.id === PANEL), 2000, 'its window to be closed as well');
  await key('input');
  assert.equal(asked(`${SAM}/launch`).at(-1).params.list, 'inputs');
  assert.equal(asked(INSTALL).length, 0, 'it was there');
  const apps = JSON.stringify((await s.call('GET', '/api/apps')).json);
  assert.ok(apps.includes('netflix') && !apps.includes(PANEL), 'the window is no app to open');
}));

test('overlay: on webOS 26, a panel that doesn\'t show gives LG\'s, and isn\'t tried a third time', () => webos26(async ({ asked, key }) => {
  const launched = (id) => asked(`${SAM}/launch`).filter((p) => p.id === id).length;
  for (const n of [1, 2]) {
    assert.deepEqual(await key('settings'), { opened: 'overlay' });
    await until(() => launched('com.webos.app.quicksettings') === n, 3000, 'LG\'s Quick Settings');
  }
  assert.deepEqual(await key('settings'), { opened: 'quickSettings' });
  assert.equal(launched(PANEL), 2);
}, { env: { HOMEPLUS_OVERLAY_OPENED_TIMEOUT_MS: '100' } }));

test('overlay: on webOS 26, a key pressed while the panel is still opening doesn\'t disturb it', () => webos26(async ({ s, asked, key, event }) => {
  await key('settings');
  assert.deepEqual(await key('settings'), { opened: 'overlay' });
  assert.deepEqual(await key('input'), { opened: 'overlay' });
  assert.deepEqual(asked(`${SAM}/launch`).map((p) => p.id), [PANEL], 'launched once');
  await s.call('GET', '/panel/', { auth: false });
  await event({ event: 'opened' });
  await key('settings');
  assert.equal(asked(`${SAM}/launch`).at(-1).params.again, 'settings', 'on show: it closes');
}));

// Home+ is in front, and says that nobody's at the remote
const warmed = (run) => webos26(async (t) => {
  const launches = () => t.asked(`${SAM}/launch`);
  assert.ok((await t.s.call('POST', '/api/home', { body: { settingsKey: true } })).json.settingsKey.on);
  await until(async () => { await t.event({ event: 'rest' }); return launches().length; }, 4000, 'the page to be read ahead');
  assert.deepEqual(launches(), [{ id: PANEL, params: { warm: true, port: t.s.port, token: t.s.token } }]);
  await run({ ...t, launches });
}, { env: { HOMEPLUS_PRELOAD_MS: '50', HOMEPLUS_PREVIEW_FOREGROUND: 'com.github.pbalazaar.homeplus' } });

test('overlay: on webOS 26, its page is read ahead once, and its window goes', () => warmed(async ({ asked, event, launches }) => {
  await event({ event: 'closed' });
  await until(() => asked(`${SAM}/closeByAppId`).some((p) => p.id === PANEL), 2000, 'its window to go');
  await event({ event: 'rest' });
  await sleep(600);
  assert.equal(launches().length, 1, 'once, and nothing opens by itself after it');
}));

test('overlay: on webOS 26, a key pressed as the page is read ahead ends that, for Home+\'s own Control Center', () => warmed(async ({ asked, key, launches }) => {
  assert.deepEqual(await key('settings'), { opened: 'controlCenter' });
  await until(() => asked(`${SAM}/closeByAppId`).some((p) => p.id === PANEL), 2000, 'its window to go');
  assert.equal(launches().length, 1);
}));

test('overlay: on webOS 26, a page that fails as it\'s read ahead brings up nothing', () => warmed(async ({ event, launches }) => {
  await event({ event: 'failed', error: 'x' });
  await sleep(600);
  assert.equal(launches().length, 1);
}));

test('overlay: on webOS 26, its page isn\'t read ahead while another app is in front', () => webos26(async ({ s, asked, event }) => {
  assert.ok((await s.call('POST', '/api/home', { body: { settingsKey: true } })).json.settingsKey.on);
  await sleep(300);
  await event({ event: 'rest' });
  assert.equal(asked(`${SAM}/launch`).length, 0);
}, { env: { HOMEPLUS_PRELOAD_MS: '50' } }));

test('overlay: on webOS 26, its own window over an app isn\'t taken for the app in front', () => {
  const info = (...ids) => ({ foregroundAppInfo: ids.map((appId) => ({ appId })) });
  const script = { getForegroundAppInfo: [[0, { appId: 'netflix' }], [50, { appId: PANEL, ...info(PANEL) }], [100, { appId: PANEL, ...info(PANEL, 'netflix') }],
    [150, { appId: '', ...info(PANEL) }], [200, { appId: 'youtube', ...info('youtube') }]] };
  return webos26(async ({ said }) => {
    await until(() => said().includes('-> youtube'), 4000, 'the last of them');
    assert.deepEqual(said().match(/foreground \S+ -> \S+/g), ['foreground - -> netflix', 'foreground netflix -> youtube']);
  }, { env: { HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify(script) } });
});

test('overlay: the webOS 26 panel\'s page is served as it is, and its API calls are taken from it alone', () => webos26(async ({ s }) => {
  const get = (p, headers) => s.call('GET', p, { auth: false, headers }).then((r) => r.status);
  for (const p of ['', 'Inter-Medium.ttf', 'Inter-SemiBold.ttf', 'glyphs/controls.png']) assert.equal(await get(`/panel/${p}`), 200, p);
  for (const p of ['panel.html', 'glyphs/../ControlCenter.qml', 'glyphs/..%2fx.png', 'glyphs/no.png', '../api-token', 'glyphs/controls.pngx']) {
    assert.equal(await get(`/panel/${p}`), 404, p);
  }
  assert.equal(await get('/panel/', { Host: 'example.com' }), 403);
  const own = `http://127.0.0.1:${s.port}`;
  const control = (Origin, auth = true) => s.call('POST', '/api/control', { auth, headers: { Origin }, body: { action: 'state' } }).then((r) => r.status);
  assert.equal(await control(own), 200);
  assert.equal(await control(own, false), 403, 'not without the token');
  for (const other of ['http://127.0.0.1:1', 'http://example.com', `${own}.example.com`, 'null', 'file://']) assert.equal(await control(other), 403, other);
}));

test('overlay: the webOS 26 page\'s words are the QML panel\'s, which are translated', () => {
  const page = fs.readFileSync(path.join(ROOT, 'native/panel/panel.html'), 'utf8'), view = fs.readFileSync(path.join(ROOT, 'native/qml/ControlCenterView.qml'), 'utf8');
  const words = [...page.matchAll(/\btr\(([^)]*)\)/g)].flatMap((m) => [...m[1].matchAll(/'([^']+)'/g)].map((w) => w[1])).filter((w) => w !== 'picture');
  assert.ok(words.length >= 6, String(words));
  for (const w of words) assert.ok(view.includes(`"${w}"`), w);
});
