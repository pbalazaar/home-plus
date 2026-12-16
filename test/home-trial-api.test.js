/* A Home button check is temporary even when the launcher disappears. Exercise the real service
 * against the preview's webOS, including the fake mounts and the config a restart will read. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, until, sleep } = require('./helpers');
const remove = require('../service/remove');

async function fixture(t, env = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-trial-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  const options = Object.assign({ HOMEPLUS_PREVIEW_FRESH: '1', HOMEPLUS_PREVIEW_KEEP_CONFIG: '1',
    HOMEPLUS_APP_DIR: path.join(dir, 'app'), HOMEPLUS_PREVIEW_LUNA_LOG: path.join(dir, 'luna.log'),
    HOMEPLUS_INPUTHOOK_BINDS: path.join(dir, 'lginputhook', 'keybinds.json') }, env);
  fs.writeFileSync(options.HOMEPLUS_PREVIEW_LUNA_LOG, '');
  let svc = await startService(dir, options);
  t.after(async () => {
    await svc.stop();
    remove.rmSync(dir, { recursive: true, force: true });
  });
  const call = (url, body, auth = true) => svc.call(body ? 'POST' : 'GET', '/api/' + url, { body, auth });
  return { dir, call, home: (body) => call('home', body),
    config: () => JSON.parse(fs.readFileSync(path.join(dir, 'config/config.json'))),
    log: (file) => fs.readFileSync(path.join(dir, file), 'utf8').split('\n').filter(Boolean).map((line) => JSON.parse(line)),
    async restart() { await svc.stop(); svc = await startService(dir, options); }
  };
}

const start = { trial: 'start', mode: 'watch', asked: true, onboarded: false };
test('Home button: only Keep saves the chosen mode and the welcome step, and only for this check', async (t) => {
  const { home, call, config, restart } = await fixture(t);
  const before = config();
  const first = (await home(start)).json;
  assert.equal(first.mode, 'watch');
  assert.ok(first.trialId);
  assert.ok(first.trialSeconds > 55 && first.trialSeconds <= 60);
  assert.deepEqual(config(), before);
  assert.equal((await home({ mode: 'off' })).status, 500, 'a concurrent change cannot take over');
  assert.equal((await home({ defaultHome: true })).status, 500);
  assert.equal((await home({ trial: 'keep' })).status, 500, 'missing ID');
  assert.equal((await home({ trial: 'restore', trialId: first.trialId })).json.mode, 'off');
  assert.deepEqual(config(), before);
  const { trialId } = (await home(start)).json;
  assert.notEqual(trialId, first.trialId);
  assert.equal((await home({ trial: 'keep', trialId: first.trialId })).status, 500, 'a late reply');
  assert.equal((await home()).json.trialId, trialId);
  await call('prefs', { largeText: 1 });
  const kept = (await home({ trial: 'keep', trialId })).json;
  assert.equal(kept.mode, 'watch');
  assert.equal(kept.trialId, '');
  assert.equal(kept.trialSeconds, 0);
  assert.equal(config().prefs.largeText, 1);
  assert.equal(config().homeAsked, true);
  assert.equal(config().onboarded, false);
  await restart();
  assert.equal((await home()).json.mode, 'watch');
  assert.equal((await home(start)).status, 500, 'already using Home+');
});

test('Home button: Give Me More Time renews the countdown, then LG Home returns on its own', async (t) => {
  const { home, config, log } = await fixture(t, { HOMEPLUS_PREVIEW_REDIRECT: '1', HOMEPLUS_HOME_TRIAL_MS: '1600' });
  await home({ mode: 'off', asked: true, onboarded: true });
  const before = config();
  const { trialId, noFlashActive } = (await home({ trial: 'start', mode: 'redirect', asked: true })).json;
  assert.equal(noFlashActive, true);
  await sleep(850);
  assert.equal((await home({ trial: 'extend', trialId })).json.trialSeconds, 2);
  await sleep(850);
  assert.equal((await home()).json.trialId, trialId, 'still active beyond the first deadline');
  await until(async () => (await home()).json.mode === 'off', 5000, 'LG Home to be restored');
  assert.deepEqual(log('mount-calls').map((c) => c.cmd), ['mount', 'umount']);
  assert.deepEqual(config(), before);
  assert.equal((await home({ trial: 'keep', trialId })).status, 500);
});

test('Home button: on a TV using the key filter, Restore leaves the Settings and Input keys in place', async (t) => {
  const filters = 'com.webos.surfacemanager.keyFilters';
  const configs = { [filters]: [{ handler: 'handleSystemKeys', file: '/lg/system.js' }] };
  const { home, config } = await fixture(t, { HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({
    getConfigs: [[100, { returnValue: true, subscribed: true, configs }]]
  }) });
  await until(async () => (await home()).json.noFlashAvailable, 5000, 'the TV to report its key filter');
  await home({ settingsKey: true, inputKey: true });
  const before = config();
  const { trialId, noFlashActive } = (await home({ trial: 'start', mode: 'redirect' })).json;
  assert.ok(trialId && noFlashActive);
  const after = (await home({ trial: 'restore', trialId })).json;
  assert.equal(after.noFlashActive, false);
  assert.equal(after.mode, 'off');
  assert.ok(after.settingsKey.on && after.inputKey.on);
  assert.deepEqual(config(), before);
});

test('Home button: a service restart drops an unfinished check and releases its redirect', async (t) => {
  const { home, config, log, dir, restart } = await fixture(t, { HOMEPLUS_PREVIEW_REDIRECT: '1' });
  const before = config();
  const { trialId } = (await home({ trial: 'start', mode: 'redirect', asked: true })).json;
  assert.ok(trialId);
  const target = log('mount-calls')[0].args[2];
  fs.writeFileSync(path.join(dir, 'mountinfo'), '36 25 179:12 /lib/homeplus/home-redirect.html ' + target + ' rw - ext4 /dev/a rw\n');
  await restart();
  assert.equal((await home()).json.mode, 'off');
  assert.equal((await home({ trial: 'keep', trialId })).status, 500);
  assert.deepEqual(config(), before);
  await until(() => log('mount-calls').some((c) => c.cmd === 'umount'), 5000, 'earlier redirect to be removed');
});

test('Home button: Home Chooser takes priority even if installed during the check', async (t) => {
  const { home, config, dir } = await fixture(t);
  const before = config();
  const { trialId } = (await home(start)).json;
  assert.ok(trialId);
  const chooser = path.join(dir, 'org.webosbrew.homechooser');
  fs.mkdirSync(chooser);
  fs.writeFileSync(path.join(chooser, 'appinfo.json'), '{}');
  assert.equal((await home({ trial: 'keep', trialId })).status, 500);
  assert.equal((await home(start)).status, 500);
  assert.equal((await home()).json.mode, 'chooser');
  assert.deepEqual(config(), before);
});

test('Home button: a failed restore leaves the redirect visible, retries, and blocks a new check', async (t) => {
  const { home, dir, config } = await fixture(t, { HOMEPLUS_PREVIEW_REDIRECT: '1' });
  const before = config(), fail = path.join(dir, 'fail-umount');
  const { trialId } = (await home({ trial: 'start', mode: 'redirect' })).json;
  fs.writeFileSync(fail, 'fail');
  assert.equal((await home({ trial: 'restore', trialId })).status, 500);
  assert.equal((await home()).json.noFlashActive, true);
  assert.equal((await home(start)).status, 500);
  fs.unlinkSync(fail);
  await until(async () => (await home()).json.mode === 'off', 5000, 'the service to retry the restore');
  assert.deepEqual(config(), before);
});

test('Home button: a check never takes over another app’s LG Home redirect', async (t) => {
  const { home, dir } = await fixture(t, { HOMEPLUS_PREVIEW_REDIRECT: '1' });
  const target = path.join(dir, 'lg-home', 'index.html');
  fs.writeFileSync(path.join(dir, 'mountinfo'), '36 25 179:12 /another/index.html ' + target + ' rw - ext4 /dev/a rw\n');
  assert.equal((await home()).json.trialAvailable, false, 'reports that a temporary check is unavailable');
  assert.equal((await home({ trial: 'start', mode: 'redirect' })).status, 500);
  assert.ok(!fs.existsSync(path.join(dir, 'mount-calls')));
});

test('Home button: when an existing LG Input Hook bind owns Home, trialAvailable is false and direct mode works', async (t) => {
  const { home, dir } = await fixture(t);
  fs.mkdirSync(path.join(dir, 'lginputhook'), { recursive: true });
  fs.writeFileSync(path.join(dir, 'lginputhook', 'keybinds.json'), JSON.stringify({
    773: { action: 'launch', id: 'com.github.pbalazaar.homeplus' }
  }));
  const state = (await home()).json;
  assert.equal(state.mode, 'off');
  assert.equal(state.trialAvailable, false, 'launcher skips the temporary check when an existing Home hook is active');
  assert.equal((await home({ trial: 'start', mode: 'watch', asked: true })).status, 500);
  const direct = (await home({ mode: 'watch', asked: true })).json;
  assert.equal(direct.mode, 'watch');
});

const TTS = 'luna://com.webos.service.tts/speak';
test('Spoken guidance: private, opt-in, with a sample before the first focused label', async (t) => {
  const { call, log } = await fixture(t);
  const body = { text: 'Text & Display' };
  const speech = () => log('luna.log').filter((c) => c.uri === TTS);
  assert.equal((await call('speak', body, false)).status, 403);
  assert.equal((await call('speak', body)).status, 500);
  assert.equal(speech().length, 0);
  assert.equal((await call('prefs', { spoken: true })).json.spoken, true);
  assert.equal(speech().length, 1);
  assert.equal((await call('speak', body)).status, 200);
  assert.deepEqual(speech()[1].params, { text: body.text, clear: true });
  assert.equal((await call('speak', { text: 'x'.repeat(600) })).status, 500);
  await call('prefs', { spoken: false });
  assert.equal((await call('speak', body)).status, 500);
  assert.equal(speech().length, 2);
});

test('Spoken guidance: an unresponsive speech service leaves guidance off', async (t) => {
  const { call } = await fixture(t, { HOMEPLUS_PREVIEW_LUNA_SILENT: 'tts/speak$', HOMEPLUS_LUNA_TIMEOUT_MS: '150' });
  const r = await call('prefs', { spoken: true });
  assert.equal(r.status, 500);
  assert.match(r.json.errorText, /Spoken guidance is unavailable/);
  assert.ok(!(await call('prefs')).json.spoken);
});

test('Spoken guidance: webOS Audio Guidance already on enables spoken guidance automatically and toggles off via settingsservice', async (t) => {
  const { call, log } = await fixture(t, { HOMEPLUS_PREVIEW_AUDIO_GUIDANCE: 'on' });
  await until(async () => (await call('prefs')).json.spoken === true, 3000, 'TV Audio Guidance to enable spoken guidance');
  assert.equal((await call('speak', { text: 'Welcome to Home+' })).status, 200);
  assert.equal((await call('prefs', { spoken: false })).json.spoken, false);
  const sets = log('luna.log').filter((c) => c.uri.endsWith('/setSystemSettings') && c.params && c.params.category === 'option');
  assert.ok(sets.some((c) => c.params.settings && c.params.settings.audioGuidance === 'off'), 'turns TV Audio Guidance off');
});

test('Spoken guidance: turning on enables LG Audio Guidance automatically and reverts it if speech still fails', async (t) => {
  const ok = await fixture(t, { HOMEPLUS_PREVIEW_AUDIO_GUIDANCE: 'off' });
  await until(async () => (await ok.call('prefs')).json.spoken === false, 3000, 'initial Audio Guidance state');
  const enabled = await ok.call('prefs', { spoken: true });
  assert.equal(enabled.status, 200);
  assert.equal(enabled.json.spoken, true);
  const okSets = ok.log('luna.log').filter((c) => c.uri.endsWith('/setSystemSettings') && c.params && c.params.category === 'option');
  assert.ok(okSets.some((c) => c.params.settings && c.params.settings.audioGuidance === 'on'), 'enables TV Audio Guidance');
  assert.equal((await ok.call('speak', { text: 'Settings' })).status, 200);

  const fail = await fixture(t, { HOMEPLUS_PREVIEW_AUDIO_GUIDANCE: 'off', HOMEPLUS_PREVIEW_TTS_OFF: '1' });
  await until(async () => (await fail.call('prefs')).json.spoken === false, 3000, 'initial Audio Guidance state');
  const refused = await fail.call('prefs', { spoken: true });
  assert.equal(refused.status, 500);
  assert.match(refused.json.errorText, /Spoken guidance is unavailable/);
  assert.equal((await fail.call('prefs')).json.spoken, false);
  const failSets = fail.log('luna.log').filter((c) => c.uri.endsWith('/setSystemSettings') && c.params && c.params.category === 'option')
    .map((c) => c.params.settings && c.params.settings.audioGuidance);
  assert.deepEqual(failSets, ['on', 'off'], 'reverts TV Audio Guidance back to off on TTS failure');
});
