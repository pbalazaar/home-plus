'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const http = require('http');
const https = require('https');
const { requestOptions } = require('../service/net');
const createTrakt = require('../service/trakt');
const { mockServer, configStore, quiet, sleep, until } = require('./helpers');
const { gate } = require('./held');

const PAUSED = { type: 'movie', progress: 40, paused_at: '2026-10-20T10:00:00Z', movie: { title: 'Film', runtime: 100, ids: { imdb: 'tt0000001', trakt: 1 } } };
let server, originalRequest, held = null, paused = [];
test.beforeEach(() => { held = null; paused = []; });
test.before(async () => {
  server = await mockServer(async (req, url) => {
    if (held) await held.at(url.pathname); /* (held.js: its answer waits there) */
    if (url.pathname === '/oauth/device/code') {
      return { json: { device_code: 'device-code', user_code: 'ABCD1234',
        verification_url: 'https://trakt.tv/activate', expires_in: 600, interval: 0.01 } };
    }
    if (url.pathname === '/oauth/device/token') {
      return { json: { access_token: 'access', refresh_token: 'refresh', expires_in: 86400 } };
    }
    if (url.pathname === '/oauth/token') {
      return { json: { access_token: 'access-next', refresh_token: 'refresh-next', expires_in: 86400 } };
    }
    if (url.pathname === '/sync/playback') return { json: paused };
    return null;
  });
  originalRequest = https.request;
  https.request = (opts, cb) => http.request(Object.assign({}, opts, requestOptions(server.base + opts.path)), cb);
});
test.after(async () => {
  https.request = originalRequest;
  await server.close();
});

async function signedIn(clientId, clientSecret) {
  const store = configStore();
  const trakt = createTrakt(Object.assign({}, store, { log: quiet }));
  const start = server.hits.length;
  trakt.setup(clientId, clientSecret);
  const pending = await trakt.startDevice();
  assert.equal(pending.pending.code, 'ABCD1234');
  await until(() => trakt.status().connected, 2000, 'Trakt device sign-in');
  return { trakt, store, start };
}

function bodySince(start, path) {
  const hit = server.hits.slice(start).find((h) => h.path === path);
  assert.ok(hit, `request to ${path}`);
  return JSON.parse(hit.body);
}

test('trakt: a Client ID alone signs in and refreshes without a Client Secret', async () => {
  const { trakt, store, start } = await signedIn('public-id');
  assert.deepEqual(bodySince(start, '/oauth/device/token'), { code: 'device-code', client_id: 'public-id' });
  store.writeConfig(Object.assign({}, store.get(), { traktExpires: 0 }));
  assert.deepEqual(await trakt.playback(), []);
  assert.deepEqual(bodySince(start, '/oauth/token'), {
    refresh_token: 'refresh', client_id: 'public-id',
    redirect_uri: 'http://localhost', grant_type: 'refresh_token'
  });
  assert.equal(store.get().traktRefresh, 'refresh-next');
});

test('trakt: an older app keeps its Client Secret and OOB reply URI', async () => {
  const { trakt, store, start } = await signedIn('old-id', 'old-secret');
  assert.deepEqual(bodySince(start, '/oauth/device/token'), {
    code: 'device-code', client_id: 'old-id', client_secret: 'old-secret'
  });
  store.writeConfig(Object.assign({}, store.get(), { traktExpires: 0 }));
  assert.deepEqual(await trakt.playback(), []);
  assert.deepEqual(bodySince(start, '/oauth/token'), {
    refresh_token: 'refresh', client_id: 'old-id', client_secret: 'old-secret',
    redirect_uri: 'urn:ietf:wg:oauth:2.0:oob', grant_type: 'refresh_token'
  });
});

test('trakt: signed out while Trakt is asked whether the code was approved, it stays signed out', async () => {
  const store = configStore();
  const trakt = createTrakt(Object.assign({}, store, { log: quiet }));
  trakt.setup('id');
  held = gate('/oauth/device/token');
  await trakt.startDevice();
  await held.reached;
  assert.equal(trakt.disconnect().pending, null, 'the code is gone');
  held.open();
  await sleep(100);
  assert.equal(trakt.status().connected, false);
  assert.equal(store.get().traktAccess, undefined, 'nothing of it was kept');
  const hits = server.hits.length;
  await sleep(100);
  assert.equal(server.hits.length, hits, 'and the code isn\'t asked about again');
});

test('trakt: signed out while its sign-in is renewed, the new one isn\'t kept', async () => {
  const { trakt, store } = await signedIn('id');
  store.writeConfig(Object.assign({}, store.get(), { traktExpires: 0 })); /* (due for a new token) */
  held = gate('/oauth/token');
  const list = trakt.playback();
  await held.reached;
  trakt.disconnect();
  held.open();
  assert.deepEqual(await list, []);
  assert.equal(trakt.status().connected, false);
  assert.equal(store.get().traktAccess, undefined);
  assert.equal(store.get().traktRefresh, undefined);
});

test('trakt: a list that arrives after signing out isn\'t kept, nor shown', async () => {
  const { trakt } = await signedIn('id');
  paused = [PAUSED];
  held = gate('/sync/playback');
  const list = trakt.playback();
  await held.reached; /* Trakt is still answering */
  trakt.disconnect();
  held.open();
  assert.deepEqual(await list, []);
  assert.deepEqual(await trakt.playback(), [], 'signed out: nothing of that account\'s is shown');
});
