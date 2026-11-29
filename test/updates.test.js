'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const crypto = require('crypto');
const { createUpdates, restoreConfig } = require('../service/updates');
const release = require('../service/update-release');
const { configStore, until } = require('./helpers');
const remove = require('../service/remove');
const APP = release.APP;
function official(version, digest) {
  return {
    repository: release.UPSTREAM,
    version,
    tag: 'v' + version,
    commit: 'a'.repeat(40),
    notes: 'Release notes',
    artifact: {
      version,
      size: 1024,
      sha256: digest || 'b'.repeat(64),
      url: 'https://github.com/' + release.UPSTREAM + '/releases/download/v' + version + '/' +
        APP + '_' + version + '_all.ipk'
    }
  };
}
function fixture(extra) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-updates-'));
  const store = configStore();
  let requests = 0;
  let value = official('0.27.0');
  const options = Object.assign({
    version: '0.26.0',
    appDir: path.join(dir, 'application'),
    serviceDir: path.join(dir, 'service'),
    packageDir: path.join(dir, 'package'),
    stateDir: path.join(dir, 'state'),
    configPath: path.join(dir, 'config.json'),
    initDir: path.join(dir, 'init.d'),
    homeStateFile: path.join(dir, 'home-state.json'),
    readConfig: store.readConfig,
    writeConfig: store.writeConfig,
    startupDelay: 1,
    fetchRelease: async () => { requests++; return value; },
    launchWorker: async () => {},
    isRoot: () => true,
    foreground: () => true
  }, extra);
  return {
    dir, store, options,
    requests: () => requests,
    release: next => { value = next; },
    close() { remove.rmSync(dir, { recursive: true, force: true }); }
  };
}
function known(f, repository) {
  const app = f.options.appDir, service = f.options.serviceDir, packageDir = f.options.packageDir;
  fs.mkdirSync(app); fs.mkdirSync(service); fs.mkdirSync(packageDir);
  fs.writeFileSync(path.join(app, 'payload'), 'known');
  fs.writeFileSync(path.join(packageDir, 'packageinfo.json'), 'known package');
  const digest = crypto.createHash('sha256').update('known').digest('hex');
  const packageDigest = crypto.createHash('sha256').update('known package').digest('hex');
  fs.writeFileSync(path.join(app, 'update-info.json'), JSON.stringify({
    schemaVersion: 1,
    upstream: { repository: release.UPSTREAM, version: '0.26.0', tag: 'v0.26.0', commit: 'a'.repeat(40) },
    source: { repository, commit: 'c'.repeat(40), base: 'a'.repeat(40) },
    customised: repository !== release.UPSTREAM,
    customisations: repository === release.UPSTREAM ? [] : ['service/updates.js'],
    updater: true,
    fileHashes: { 'application/payload': digest, 'package/packageinfo.json': packageDigest }
  }));
}
async function check(controller) {
  await controller.act({ action: 'check' });
  await until(() => controller.state().phase !== 'checking');
  return controller.state();
}

test('fresh and explicitly disabled automatic checks make no requests; manual check makes one', async () => {
  for (const saved of [undefined, false]) {
    const f = fixture();
    if (saved !== undefined) f.store.writeConfig({ updates: { automatic: saved } });
    const controller = createUpdates(f.options);
    try {
      controller.start();
      await new Promise(resolve => setTimeout(resolve, 30));
      for (let i = 0; i < 20; i++) controller.state();
      assert.strictEqual(controller.state().automatic, false);
      assert.strictEqual(f.requests(), 0);
      const state = await check(controller);
      assert.strictEqual(f.requests(), 1);
      assert.strictEqual(state.phase, 'ready');
      assert.strictEqual(state.prompt, false);
    } finally { controller.close(); f.close(); }
  }
});

test('enabled notice-only cache is refreshed once; disabled cache remains network silent', async () => {
  for (const automatic of [true, false]) {
    const f = fixture();
    f.store.writeConfig({ updates: { automatic, cached: {
      repository: release.UPSTREAM, version: '0.27.0', tag: 'v0.27.0', notes: 'notice cache'
    }, nextCheck: Date.now() + 86400000 } });
    const controller = createUpdates(f.options);
    try {
      controller.start();
      await new Promise(resolve => setTimeout(resolve, 30));
      assert.strictEqual(f.requests(), automatic ? 1 : 0);
    } finally { controller.close(); f.close(); }
  }
});

test('keep persists across restart and a newer version prompts after the 24 hour cadence is recorded', async () => {
  const f = fixture();
  f.store.writeConfig({ updates: { automatic: true } });
  let controller = createUpdates(f.options);
  try {
    let state = await check(controller);
    assert.strictEqual(state.prompt, true);
    assert.match(state.warning, /unverified/i);
    await controller.act({ action: 'keep', version: state.upstreamVersion });
    assert.strictEqual(controller.state().prompt, false);
    const config = f.store.readConfig();
    assert.strictEqual(config.updates.nextCheck - config.updates.lastCheck, 24 * 60 * 60 * 1000);
    controller.close();
    controller = createUpdates(f.options);
    assert.strictEqual(controller.state().prompt, false);
    f.release(official('0.28.0'));
    state = await check(controller);
    assert.strictEqual(state.prompt, true);
  } finally { controller.close(); f.close(); }
});

test('exact confirmation is required and changed official metadata prevents installation', async () => {
  let launches = 0;
  const f = fixture({ launchWorker: async () => { launches++; } });
  const controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    assert.strictEqual(state.canInstallUpstream, true);
    assert.match(state.warning, /drops custom code/i);
    await assert.rejects(controller.act({ action: 'install', version: state.upstreamVersion, confirmation: 'bad' }), /confirmation/i);
    await assert.rejects(controller.act({ action: 'install', version: state.upstreamVersion,
      confirmation: state.confirmation, target: 'preserve' }), /target/i);
    f.release(official('0.27.0', 'c'.repeat(64)));
    await controller.act({ action: 'install', version: state.upstreamVersion, confirmation: state.confirmation, target: 'upstream' });
    await until(() => controller.state().phase !== 'installing');
    assert.strictEqual(launches, 0);
    assert.match(controller.state().message, /changed/i);
  } finally { controller.close(); f.close(); }
});

test('confirmed official release is the only package passed to the independent worker', async () => {
  let launched;
  const f = fixture({ launchWorker: async options => { launched = options; } });
  const controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    await controller.act({ action: 'install', version: state.upstreamVersion, confirmation: state.confirmation, target: 'upstream' });
    await until(() => !!launched);
    assert.deepStrictEqual(launched.artifact, official('0.27.0').artifact);
    assert.strictEqual(launched.confirmation, state.confirmation);
    assert.strictEqual(launched.target, 'upstream');
  } finally { controller.close(); f.close(); }
});

test('verified installed fork fixes the feed and passes its immutable preserved package to the worker', async () => {
  let feed, launched;
  const upstream = official('0.27.0');
  const source = { repository: 'MoBluey/home-plus', commit: 'c'.repeat(40), base: 'a'.repeat(40),
    bases: ['d'.repeat(40), 'e'.repeat(40)] };
  const digest = 'f'.repeat(64);
  const artifact = { version: '0.27.0', size: 2048, sha256: digest,
    url: 'https://github.com/MoBluey/home-plus/releases/download/upstream-v0.27.0/' + APP +
      '_0.27.0_' + source.commit.slice(0, 12) + '_' + digest.slice(0, 12) + '_all.ipk' };
  const result = { schemaVersion: 1, upstream, source, status: 'ready', message: 'ready', conflicts: [],
    customisations: ['service/updates.js'], artifact };
  const f = fixture({
    fetchRelease: async repository => { feed = repository; return { upstream, result }; },
    launchWorker: async options => { launched = options; }
  });
  known(f, source.repository);
  const controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    assert.strictEqual(feed, source.repository);
    assert.strictEqual(state.currentSource, 'Custom build');
    assert.strictEqual(state.canInstallPreserved, true);
    assert.strictEqual(state.canInstallUpstream, true);
    await controller.act({ action: 'install', version: state.upstreamVersion, confirmation: state.confirmation, target: 'preserve' });
    await until(() => !!launched);
    assert.deepStrictEqual(launched.artifact, artifact);
    assert.strictEqual(launched.target, 'preserve');
  } finally { controller.close(); f.close(); }
});

test('package metadata drift makes installed provenance unknown and disables preservation', async () => {
  let feed = 'not checked';
  const f = fixture({ fetchRelease: async repository => { feed = repository; return official('0.27.0'); } });
  known(f, 'MoBluey/home-plus');
  fs.writeFileSync(path.join(f.options.packageDir, 'packageinfo.json'), 'changed package');
  const controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    assert.strictEqual(feed, null);
    assert.strictEqual(state.currentSource, 'Unknown build');
    assert.strictEqual(state.canInstallPreserved, false);
    assert.strictEqual(state.canInstallUpstream, true);
  } finally { controller.close(); f.close(); }
});

test('package runtime-looking basenames are not exempt from drift detection', async () => {
  let feed = 'not checked';
  const f = fixture({ fetchRelease: async repository => { feed = repository; return official('0.27.0'); } });
  known(f, 'MoBluey/home-plus');
  fs.mkdirSync(path.join(f.options.packageDir, 'cache'));
  fs.writeFileSync(path.join(f.options.packageDir, 'cache', 'state'), 'manual package payload');
  const controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    assert.strictEqual(feed, null);
    assert.strictEqual(state.currentSource, 'Unknown build');
    assert.strictEqual(state.canInstallPreserved, false);
  } finally { controller.close(); f.close(); }
});

test('older releases, duplicate requests and corrupt durable state fail closed', async () => {
  const old = fixture({ fetchRelease: async () => official('0.25.0') });
  let controller = createUpdates(old.options);
  try {
    const state = await check(controller);
    assert.strictEqual(state.canInstallUpstream, false);
    assert.strictEqual(state.prompt, false);
  } finally { controller.close(); old.close(); }

  let finish;
  const f = fixture({ launchWorker: () => new Promise(resolve => { finish = resolve; }) });
  controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    const action = { action: 'install', version: state.upstreamVersion, confirmation: state.confirmation, target: 'upstream' };
    await controller.act(action);
    await assert.rejects(controller.act(action), /already running/i);
    await until(() => typeof finish === 'function');
    finish();
  } finally { controller.close(); f.close(); }

  const bad = fixture();
  controller = createUpdates(bad.options);
  try {
    const state = await check(controller);
    fs.mkdirSync(bad.options.stateDir);
    fs.writeFileSync(path.join(bad.options.stateDir, 'transaction.json'), '{');
    assert.strictEqual(controller.busy(), true);
    assert.strictEqual(controller.state().phase, 'recovering');
    await assert.rejects(controller.act({ action: 'install', version: state.upstreamVersion,
      confirmation: state.confirmation, target: 'upstream' }), /already running/i);
  } finally { controller.close(); bad.close(); }
});

test('failed checks retry in one hour and only strict official releases are accepted', async () => {
  let now = 1000;
  const f = fixture({ now: () => now, fetchRelease: async () => { throw new Error('offline'); } });
  const controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    assert.strictEqual(state.phase, 'error');
    assert.strictEqual(f.store.readConfig().updates.nextCheck, now + 60 * 60 * 1000);
  } finally { controller.close(); f.close(); }

  for (const value of [
    Object.assign({}, official('9.0.0'), { repository: 'Other/fork' }),
    Object.assign({}, official('9.0.0'), { commit: 'bad' }),
    Object.assign({}, official('9.0.0'), { artifact: Object.assign({}, official('9.0.0').artifact, {
      url: official('9.0.0').artifact.url.replace(release.UPSTREAM, 'Other/fork') }) })
  ]) {
    const x = fixture({ fetchRelease: async () => value });
    const c = createUpdates(x.options);
    try { assert.strictEqual((await check(c)).phase, 'error'); }
    finally { c.close(); x.close(); }
  }
});

test('config recovery restores updater-owned Home keys without overwriting concurrent changes', () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-config-'));
  const configPath = path.join(dir, 'config.json');
  const configBackup = path.join(dir, 'backup.json');
  fs.writeFileSync(configBackup, JSON.stringify({ homeMode: 'redirect', homeOverride: true, account: 'old', layout: ['old'] }));
  fs.writeFileSync(configPath, JSON.stringify({ homeMode: 'watch', homeOverride: false, account: 'new', layout: ['new'], updates: { automatic: true } }));
  let written;
  try {
    restoreConfig({ configPath, configBackup }, value => { written = value; fs.writeFileSync(configPath, JSON.stringify(value)); });
    assert.strictEqual(written.homeMode, 'redirect');
    assert.strictEqual(written.homeOverride, true);
    assert.strictEqual(written.account, 'new');
    assert.deepStrictEqual(written.layout, ['new']);
    assert.deepStrictEqual(written.updates, { automatic: true });
  } finally { remove.rmSync(dir, { recursive: true, force: true }); }
});
