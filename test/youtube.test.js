/* YouTube's Top Shelf from the owner's subscriptions, through the service's API. The module's own tests are in
 * service/test/youtube_test.c. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService } = require('./helpers');

const APP = 'youtube.leanback.v4';

/* The service on the preview's stand-in TV and Google (tools/native-preview/harness.js: HOMEPLUS_PREVIEW_YOUTUBE) */
test('youtube api: its Top Shelf through the service, a video opened in YouTube, signing out and a new code', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-youtube-api-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix,youtube.leanback.v4|YouTube');
  const log = path.join(d, 'luna.log');
  const s = await startService(d, { HOMEPLUS_PREVIEW_YOUTUBE: '1', HOMEPLUS_PREVIEW_LUNA_LOG: log });
  const launches = () => fs.readFileSync(log, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l))
    .filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params);
  try {
    const shelf = (await s.call('GET', `/api/featured?app=${APP}`)).json;
    assert.equal(shelf.kind, 'subscriptions');
    assert.deepEqual(shelf.items.map((i) => i.name), ['What Happens to Light Near a Black Hole', 'The Perfect Loaf, Explained',
      'Building a Cabin by Hand: Year One', 'Three Days on the Coastal Path', 'Wiring the Workshop'], 'no Short, nothing live');
    assert.equal(shelf.items[0].genre, 'Low Orbit');
    assert.equal(shelf.items[0].note, '14 min  ·  3 hours ago');
    assert.match(shelf.items[0].background, /^\/img\/[0-9a-f]{16}$/, 'its pictures come through the service');

    const opened = await s.call('POST', '/api/launch', { body: { id: APP, recommendationId: shelf.items[0].id, toast: 'Search for it in YouTube' } });
    assert.equal(opened.json.returnValue, true);
    assert.deepEqual(launches(), [{ id: APP, replaceParams: { deeplinkingParams: { target: '$CONTENTID', value: 'v=previewvid0' } } }]);

    assert.deepEqual((await s.call('GET', '/api/youtube/status')).json, { configured: true, connected: true, pending: null, error: '' });
    assert.equal((await s.call('GET', '/api/continue?source=stremio')).json.youtube.connected, true, 'for Settings -> Accounts');
    assert.deepEqual((await s.call('POST', '/api/youtube/disconnect')).json, { configured: true, connected: false, pending: null, error: '' });
    const after = (await s.call('GET', `/api/featured?app=${APP}`)).json;
    assert.notEqual(after.kind, 'subscriptions', 'signed out: not your subscriptions');
    assert.deepEqual((await s.call('POST', '/api/youtube/link')).json, { configured: true, connected: false,
      pending: { code: 'HPL-STV-QRCD', url: 'google.com/device' }, error: '' });
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('youtube api: YouTube AdFree without deeplinkingParams opens a video via contentTarget params', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-youtube-adfree-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix,youtube.leanback.v4|YouTube');
  const log = path.join(d, 'luna.log');
  const s = await startService(d, { HOMEPLUS_PREVIEW_YOUTUBE: 'adfree', HOMEPLUS_PREVIEW_LUNA_LOG: log });
  const events = () => fs.readFileSync(log, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l));
  try {
    const shelf = (await s.call('GET', `/api/featured?app=${APP}`)).json;
    assert.equal(shelf.kind, 'subscriptions');
    const opened = await s.call('POST', '/api/launch', { body: { id: APP, recommendationId: shelf.items[0].id, toast: 'Search for it in YouTube' } });
    assert.equal(opened.json.returnValue, true);
    const launches = events().filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params);
    assert.deepEqual(launches, [{ id: APP, params: { contentTarget: 'v=previewvid0' } }]);
    assert.equal(events().some((l) => l.uri === 'luna://com.webos.notification/createToast'), false, 'no fallback toast when video launched directly');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});
