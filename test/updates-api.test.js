'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, until } = require('./helpers');
const remove = require('../service/remove');

test('authenticated updates route performs a manual check and persists suppression', async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-update-notice-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  const log = path.join(dir, 'actions.jsonl');
  let service;
  try {
    service = await startService(dir, {
      HOMEPLUS_PREVIEW_UPDATES: 'ready', HOMEPLUS_PREVIEW_UPDATE_LOG: log,
      HOMEPLUS_INITD_DIR: path.join(dir, 'init.d'), HOMEPLUS_DEFAULT_HOME_DIR: path.join(dir, 'home-state'),
      HOMEPLUS_INPUTHOOK_BINDS: path.join(dir, 'keys.json')
    });
    assert.strictEqual((await service.call('GET', '/api/updates', { auth: false })).status, 403);
    let state = (await service.call('GET', '/api/updates')).json;
    assert.strictEqual(state.automatic, false);
    assert.strictEqual(state.phase, 'idle');
    assert.strictEqual((await service.call('POST', '/api/updates', { body: { action: 'install' } })).status, 500);
    state = (await service.call('POST', '/api/updates', { body: { action: 'check' } })).json;
    assert.strictEqual(state.phase, 'checking');
    await until(async () => (await service.call('GET', '/api/updates')).json.phase === 'ready');
    state = (await service.call('GET', '/api/updates')).json;
    assert.strictEqual(state.upstreamVersion, '99.0.0');
    assert.strictEqual(state.summary, 'Home+ 99.0.0 is in the Homebrew Channel.');
    assert.strictEqual(state.notes, undefined);
    await service.call('POST', '/api/updates', { body: { action: 'keep', version: state.upstreamVersion } });
    assert.strictEqual((await service.call('GET', '/api/updates')).json.ignoredVersion, '99.0.0');
    const actions = fs.readFileSync(log, 'utf8').trim().split('\n').map(JSON.parse);
    assert.deepStrictEqual(actions.map(action => action.action), ['install', 'check', 'keep']);
  } finally {
    if (service) await service.stop();
    remove.rmSync(dir, { recursive: true, force: true });
  }
});
