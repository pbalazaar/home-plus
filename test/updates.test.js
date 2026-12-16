'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const { createUpdates } = require('../service/updates');
const { configStore, until } = require('./helpers');

// a release as the Homebrew Channel's list gives it (update-release.js)
const listed = version => ({ id: 'com.github.pbalazaar.homeplus', version });
function fixture(extra) {
  const store = configStore();
  let requests = 0, value = listed('0.27.0');
  const options = Object.assign({
    version: '0.26.0', readConfig: store.readConfig, writeConfig: store.writeConfig, startupDelay: 1,
    fetchRelease: async () => { requests++; return value; }
  }, extra);
  return { store, options, requests: () => requests, release: next => { value = listed(next); } };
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
      for (let i = 0; i < 20; i++) controller.state(); // normal launcher polling is local only
      assert.strictEqual(controller.state().automatic, false);
      assert.strictEqual(f.requests(), 0);
      const state = await check(controller);
      assert.strictEqual(f.requests(), 1);
      assert.strictEqual(state.phase, 'ready');
      assert.strictEqual(state.upstreamVersion, '0.27.0');
      assert.strictEqual(state.prompt, false);
    } finally { controller.close(); }
  }
});

test('saved true checks automatically, keeps for that release, and prompts only for a newer one', async () => {
  const f = fixture();
  f.store.writeConfig({ updates: { automatic: true } });
  let controller = createUpdates(f.options);
  try {
    controller.start();
    await until(() => f.requests() === 1);
    await until(() => controller.state().phase !== 'checking');
    let state = controller.state();
    assert.strictEqual(state.prompt, true);
    await controller.act({ action: 'keep', version: state.upstreamVersion });
    assert.strictEqual(controller.state().prompt, false);
    const config = f.store.readConfig();
    assert.strictEqual(config.updates.nextCheck - config.updates.lastCheck, 24 * 60 * 60 * 1000);
    controller.close();
    controller = createUpdates(f.options);
    assert.strictEqual(controller.state().prompt, false);
    f.release('0.28.0');
    state = await check(controller);
    assert.strictEqual(state.prompt, true);
    assert.strictEqual(state.upstreamVersion, '0.28.0');
  } finally { controller.close(); }
});

test('the next check is a day after the last one to the millisecond, on a clock that moves between readings', async () => {
  let clock = 1000;
  const f = fixture({ now: () => clock++ }), controller = createUpdates(f.options);
  try {
    await check(controller);
    const saved = f.store.readConfig().updates;
    assert.strictEqual(saved.nextCheck - saved.lastCheck, 24 * 60 * 60 * 1000);
  } finally { controller.close(); }
});

test('failed checks retry after one hour and invalid or stale releases never prompt', async () => {
  let clock = 1000, state;
  const f = fixture({ now: () => clock, fetchRelease: async () => { throw new Error('offline'); } });
  const controller = createUpdates(f.options);
  try {
    state = await check(controller);
    assert.strictEqual(state.phase, 'error');
    assert.strictEqual(f.store.readConfig().updates.nextCheck, clock + 60 * 60 * 1000);
  } finally { controller.close(); }
  for (const value of [
    { id: 'org.example.other', version: '9.0.0' },
    listed('0.25.0')
  ]) {
    const x = fixture({ fetchRelease: async () => value }), c = createUpdates(x.options);
    try {
      state = await check(c);
      assert.strictEqual(state.prompt, false);
      assert.notEqual(state.phase, 'ready');
    } finally { c.close(); }
  }
});

test('a newer release says where it is installed, and carries no release notes', async () => {
  const f = fixture(), controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    assert.strictEqual(state.summary, 'Home+ 0.27.0 is in the Homebrew Channel.');
    assert.strictEqual(state.message, 'To update, choose Home+ there and press Update.');
    assert.strictEqual('notes' in state, false);
    assert.deepStrictEqual(f.store.readConfig().updates.cached, listed('0.27.0'));
  } finally { controller.close(); }
});

test('a release an older Home+ cached from GitHub shows no notice, and the next check replaces it', async () => {
  const f = fixture();
  f.store.writeConfig({ updates: { automatic: true, nextCheck: Date.now() + 60 * 60 * 1000,
    cached: { repository: 'pbalazaar/home-plus', version: '0.27.0', tag: 'v0.27.0', notes: 'Release notes' } } });
  const controller = createUpdates(f.options);
  try {
    assert.strictEqual(controller.state().phase, 'idle');
    assert.strictEqual(controller.state().prompt, false);
    assert.strictEqual(f.requests(), 0);
    const state = await check(controller);
    assert.strictEqual(state.prompt, true);
    assert.deepStrictEqual(f.store.readConfig().updates.cached, listed('0.27.0'));
  } finally { controller.close(); }
});

test('only check, automatic and keep actions exist', async () => {
  const f = fixture(), controller = createUpdates(f.options);
  try {
    const state = await check(controller);
    await assert.rejects(controller.act({ action: 'keep', version: '0.26.0' }), /changed/);
    await controller.act({ action: 'keep', version: state.upstreamVersion });
    await assert.rejects(controller.act({ action: 'install', version: state.upstreamVersion }), /Unknown/);
  } finally { controller.close(); }
});

test('a writeConfig failure during error handling does not permanently wedge update checks', async () => {
  let failWrite = true, failFetch = true;
  const store = configStore();
  const f = fixture({
    readConfig: store.readConfig,
    writeConfig: (c) => { if (failWrite) throw new Error('disk full'); store.writeConfig(c); },
    fetchRelease: async () => { if (failFetch) throw new Error('offline'); return listed('0.27.0'); }
  });
  const controller = createUpdates(f.options);
  try {
    let state = await check(controller);
    assert.strictEqual(state.phase, 'error');
    failWrite = false;
    failFetch = false;
    state = await check(controller);
    assert.strictEqual(state.phase, 'ready');
    assert.strictEqual(state.upstreamVersion, '0.27.0');
  } finally { controller.close(); }
});
