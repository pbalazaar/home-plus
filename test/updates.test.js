'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const { createUpdates } = require('../service/updates');
const { configStore, until } = require('./helpers');

const upstream = version => ({ repository: 'pbalazaar/home-plus', version, tag: 'v' + version, notes: 'Release notes' });
function fixture(extra) {
  const store = configStore();
  let requests = 0, value = upstream('0.27.0');
  const options = Object.assign({
    version: '0.26.0', readConfig: store.readConfig, writeConfig: store.writeConfig, startupDelay: 1,
    fetchRelease: async () => { requests++; return value; }
  }, extra);
  return { store, options, requests: () => requests, release: next => { value = upstream(next); } };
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
    { repository: 'Other/fork', version: '9.0.0', tag: 'v9.0.0' },
    upstream('0.25.0')
  ]) {
    const x = fixture({ fetchRelease: async () => value }), c = createUpdates(x.options);
    try {
      state = await check(c);
      assert.strictEqual(state.prompt, false);
      assert.notStrictEqual(state.phase, 'ready');
    } finally { c.close(); }
  }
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
