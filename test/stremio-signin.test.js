/* Stremio's sign-in and sign-out, against stand-ins for its servers: what's saved, signed in or signed out of while
 * one of them is still answering isn't undone by the answer. The whole service: these live in service.js. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { mockServer, startService, sleep } = require('./helpers');
const { gate } = require('./held');

/* a service with Stremio signed in (the preview's), and its config.json as it is */
async function fixture(t, env) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-stremio-signin-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'stremio|Stremio');
  const svc = await startService(dir, env);
  t.after(async () => {
    await svc.stop();
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  });
  return { svc, config: () => JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8')) };
}

test('stremio: signing out is at once, and a setting saved while Stremio is told stays', async (t) => {
  let held = null;
  const api = await mockServer(async (req, url) => { /* api.strem.io */
    if (held) await held.at(url.pathname);
    return { json: { result: url.pathname === '/api/datastoreGet' ? [] : {} } };
  });
  t.after(() => api.close());
  const { svc, config } = await fixture(t, { HOMEPLUS_PREVIEW_HTTPS: api.base });
  assert.equal(config().stremioAuthKey, 'preview');
  held = gate('/api/logout');
  const out = svc.call('POST', '/api/stremio/disconnect', { body: {} }).catch((e) => e);
  await held.reached; /* Stremio is being told */
  assert.equal(config().stremioAuthKey, undefined, 'signed out here already');
  assert.equal((await svc.call('GET', '/api/stremio/status')).json.connected, false);
  assert.equal((await svc.call('POST', '/api/prefs', { body: { sounds: false } })).status, 200); /* a setting, changed meanwhile */
  held.open();
  assert.equal((await out).json.connected, false);
  assert.equal(config().prefs.sounds, false, 'still as it was set');
  assert.equal(config().stremioAuthKey, undefined);
});

test('stremio: signed out while its code is asked about, it stays signed out', async (t) => {
  let held = null;
  const link = await mockServer(async (req, url) => { /* link.stremio.com */
    if (held) await held.at(url.pathname);
    if (url.pathname === '/api/v2/create') return { json: { result: { code: 'ABCD', link: 'https://link.stremio.com/?code=ABCD', qrcode: '' } } };
    if (url.pathname === '/api/v2/read') return { json: { result: { authKey: 'approved-late' } } }; /* approved on a phone */
    return null;
  });
  t.after(() => link.close());
  const { svc, config } = await fixture(t, { HOMEPLUS_STREMIO_LINK: link.base });
  held = gate('/api/v2/read');
  assert.equal((await svc.call('POST', '/api/stremio/link', { body: {} })).json.pending.code, 'ABCD');
  await held.reached; /* (3 s on: the code is being asked about) */
  assert.equal((await svc.call('POST', '/api/stremio/disconnect', { body: {} })).json.pending, null, 'the code is gone');
  held.open();
  await sleep(300);
  assert.equal((await svc.call('GET', '/api/stremio/status')).json.connected, false);
  assert.equal(config().stremioAuthKey, undefined, 'nothing of it was kept');
  const asked = link.hits.length;
  await sleep(3300); /* (past when it would have been asked about again) */
  assert.equal(link.hits.length, asked, 'and the code isn\'t asked about again');
});
