'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const createSettings = require('../service/settings');

function settings(updates) {
  return createSettings({ updates, log: () => {}, readConfig: () => ({}), setPrefs: () => {},
    home: async () => ({ mode: 'off', settingsKey: { available: false }, inputKey: {} }), setHome: () => {},
    apps: async () => [], tvApps: async () => [], accounts: () => ({ stremio: {}, trakt: {}, jellyfin: {}, plex: {}, emby: {}, tmdb: {} }),
    version: '0.26.0', elevated: () => true });
}

test('QML About exposes manual and opt-in automatic release checks', async () => {
  let automatic = false;
  const actions = [];
  const updates = { state: () => ({ automatic }), act: async body => { actions.push(body); automatic = body.enabled; } };
  const service = settings(updates);
  let about = (await service.state()).pages.find(page => page.id === 'about');
  assert.strictEqual(about.rows.find(row => row.id === 'checkUpdates').page, 'updates');
  assert.strictEqual(about.rows.find(row => row.id === 'automaticUpdates').value, 'Off');
  await service.act('automaticUpdates', 1);
  assert.deepStrictEqual(actions, [{ action: 'automatic', enabled: true }]);
  about = (await service.state()).pages.find(page => page.id === 'about');
  assert.strictEqual(about.rows.find(row => row.id === 'automaticUpdates').value, 'On');
});
