/* config.json can't be written (its folder's disk is full, say): whoever asked for a change is told, and everything is
 * as it was. On the real service. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { mockServer, startService } = require('./helpers');

const ROOT_USER = !!process.getuid && process.getuid() === 0;

test('a config.json that Node\'s service kept is read as it read it', async (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-config-old-'));
  const file = path.join(dir, 'config', 'config.json');
  fs.mkdirSync(path.join(dir, 'config'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  /* a name cut in the middle of an emoji, and a file someone added lines to: the last of two with one name counts */
  fs.writeFileSync(file, `{"homeAsked":true,"homeMode":"watch","prefs":{"sounds":false,"clock24":true},
    "plex":{"token":"t","user":"Bob","user":"Ann \\ud83d","url":"http://127.0.0.1:1","server":"Plex","serverToken":"t"},"homeMode":"off"}`);
  const svc = await startService(dir, { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' });
  t.after(async () => {
    await svc.stop();
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  });
  const plex = (await svc.call('GET', '/api/plex/status')).json;
  assert.deepEqual([plex.connected, plex.user], [true, 'Ann \ufffd']);
  assert.equal((await svc.call('GET', '/api/home')).json.mode, 'off');
  assert.equal((await svc.call('GET', '/api/prefs')).json.sounds, false);
  assert.equal((await svc.call('POST', '/api/prefs', { body: { clock24: false } })).status, 200);
  const kept = JSON.parse(fs.readFileSync(file, 'utf8'));
  assert.deepEqual([kept.homeMode, kept.prefs.sounds, kept.prefs.clock24, kept.plex.token], ['off', false, false, 't']);
});

test('a damaged config.json is kept beside the new one, and the log says so without what was in it', async (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-config-damaged-'));
  const file = path.join(dir, 'config', 'config.json'), damaged = '{"plex":{"token":"a-secret"},"layout":{"order":["b","a"],';
  fs.mkdirSync(path.join(dir, 'config'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  fs.writeFileSync(file, damaged, { mode: 0o644 });
  const svc = await startService(dir, { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' });
  t.after(async () => {
    await svc.stop();
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  });
  assert.equal((await svc.call('POST', '/api/prefs', { body: { clock24: true } })).status, 200);
  assert.equal(JSON.parse(fs.readFileSync(file, 'utf8')).prefs.clock24, true);
  assert.equal(fs.readFileSync(`${file}.damaged`, 'utf8'), damaged);
  assert.equal(fs.statSync(`${file}.damaged`).mode & 0o777, 0o600);
  const log = fs.readFileSync(path.join(dir, 'service.log'), 'utf8');
  assert.equal(log.match(/config\.json is damaged/g).length, 1);
  assert.ok(!log.includes('a-secret'));

  /* one that can't be read (here: too big) is no empty layout: the launcher would save one over it */
  fs.truncateSync(file, 5 * 1024 * 1024);
  assert.equal((await svc.call('GET', '/api/layout')).status, 500);
});

test('a change that can\'t be saved is refused, and changes nothing', { skip: ROOT_USER && 'root writes to a locked folder' }, async (t) => {
  const online = await mockServer(async () => ({ json: {} })); /* Stremio, Google and the media servers */
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-config-save-'));
  const folder = path.join(dir, 'config'), file = path.join(folder, 'config.json');
  const later = Date.now() + 24 * 3600 * 1000;
  fs.mkdirSync(folder);
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  fs.writeFileSync(path.join(folder, 'wallpaper.jpg'), 'a picture');
  fs.writeFileSync(file, JSON.stringify({
    homeAsked: true, homeMode: 'off', prefs: { sounds: true }, controlCenter: [{ id: 'power', size: 'small' }, { id: 'settings', size: 'small' }],
    stremioAuthKey: 'key', stremioOriginToken: 'f'.repeat(32),
    traktClientId: 'id', traktAccess: 'access', traktRefresh: 'refresh', traktExpires: later,
    youtubeClientId: 'x.apps.googleusercontent.com', youtubeClientSecret: 's', youtubeAccess: 'access', youtubeRefresh: 'refresh', youtubeExpires: later,
    plex: { token: 't', user: 'u', url: online.base, server: 'Plex', serverToken: 't' },
    jellyfin: { url: online.base, name: 'Jellyfin', userId: '1', user: 'u', token: 't' },
    emby: { url: online.base, name: 'Emby', userId: '1', user: 'u', token: 't' }
  }));
  const svc = await startService(dir, { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1', HOMEPLUS_PREVIEW_HTTPS: online.base, HOMEPLUS_GOOGLE_OAUTH: online.base });
  t.after(async () => {
    await svc.stop();
    await online.close();
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  });
  const EVERY = ['stremio', 'trakt', 'youtube', 'plex', 'jellyfin', 'emby', 'stremio-origin'];
  const accounts = async () => {
    const all = await Promise.all(EVERY.map((a) => svc.call('GET', `/api/${a}/status`)));
    return EVERY.filter((a, i) => all[i].json.connected || all[i].json.paired);
  };
  assert.deepEqual(await accounts(), EVERY, 'signed in everywhere');

  const changes = [
    ['/api/prefs', { sounds: false }],
    ['/api/control', { action: 'layout', controls: [{ id: 'soundMode', size: 'wide' }] }],
    ['/api/control', { action: 'reset' }],
    ['/api/jellyfin/server', { url: 'http://192.168.1.9:8096' }],
    ['/api/stremio/disconnect', {}], ['/api/trakt/disconnect', {}], ['/api/youtube/disconnect', {}], ['/api/plex/disconnect', {}],
    ['/api/jellyfin/disconnect', {}], ['/api/emby/disconnect', {}], ['/api/stremio-origin/forget', {}]
  ];
  const before = fs.readFileSync(file, 'utf8');
  fs.chmodSync(folder, 0o500);
  try {
    for (const [p, body] of changes) {
      const r = await svc.call('POST', p, { body });
      assert.deepEqual([r.status, r.json], [500, { returnValue: false, errorText: 'config.json can\'t be written' }], `${p} ${JSON.stringify(body)}`);
    }
    const removed = await svc.call('POST', '/api/wallpaper', { body: { remove: true } }); /* (beside it, as hard to remove) */
    assert.deepEqual([removed.status, removed.json.errorText], [500, 'the wallpaper can\'t be removed: Permission denied']);
    /* a sign-in that couldn't be kept isn't begun */
    for (const a of ['stremio', 'trakt', 'youtube', 'plex', 'jellyfin']) {
      const r = await svc.call('POST', `/api/${a}/link`, { body: {} });
      assert.deepEqual([r.status, r.json.pending, r.json.error], [200, null, 'config.json can\'t be written'], a);
    }
  } finally {
    fs.chmodSync(folder, 0o700);
  }
  assert.equal(fs.readFileSync(file, 'utf8'), before);
  assert.deepEqual(await accounts(), EVERY, 'still signed in');
  assert.deepEqual((await svc.call('GET', '/api/control')).json.controls.map((c) => c.id), ['power', 'settings']);
  assert.deepEqual(online.hits.map((h) => h.path).filter((p) => /logout|revoke|code|create|initiate/i.test(p)), [],
    'nobody was told of a sign-out, or asked for a code');

  for (const [p, body] of changes) assert.equal((await svc.call('POST', p, { body })).status, 200, `${p}, once it can be written again`);
  assert.deepEqual(await accounts(), []);
});
