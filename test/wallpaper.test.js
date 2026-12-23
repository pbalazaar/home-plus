/* The wallpaper: a picture of the owner's own behind apps with no artwork, sent from a phone through the keys page.
 * The real service: its routes, the page and the picture a phone sends to it, and what an app with no artwork is
 * given for its Top Shelf with one. The module's own tests are in service/test/wallpaper_test.c. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const vm = require('vm');
const { startService, sleep, until } = require('./helpers');

const MAX_BYTES = 4 * 1024 * 1024; /* the most a picture may weigh (WALLPAPER_MAX_BYTES) */

/* A JPEG as far as its header goes: w x h, with a frame header of that marker (0xc0: baseline), so many parts
 * of so many bits, and some picture data. No decoder would show it: the service has none, and reads no further. */
function jpeg(w, h, { marker = 0xc0, parts = 3, bits = 8, fill = 64, end = [0xff, 0xd9] } = {}) {
  const frame = Buffer.alloc(8 + parts * 3);
  frame.writeUInt16BE(frame.length, 0);
  frame[2] = bits;
  frame.writeUInt16BE(h, 3);
  frame.writeUInt16BE(w, 5);
  frame[7] = parts;
  return Buffer.concat([
    Buffer.from([0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10]), Buffer.from('JFIF\0\x01\x01\0\0\x01\0\x01\0\0', 'latin1'),
    Buffer.from([0xff, marker]), frame,
    Buffer.from([0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3f, 0x00]), Buffer.alloc(fill, 0x55),
    Buffer.from(end)
  ]);
}

let svc, dir;
const call = (...args) => svc.call(...args);
const configFile = (name) => path.join(dir, 'config', name);

/* a request as a phone's browser makes it (no token: the page's address is its key) */
function ask(url, { method = 'GET', body, type, token } = {}) {
  return new Promise((resolve, reject) => {
    const headers = Object.assign({}, type ? { 'Content-Type': type } : {}, body ? { 'Content-Length': body.length } : {}, token ? { 'X-Homeplus-Token': token } : {});
    const req = http.request(url, { method, headers }, (res) => {
      const parts = [];
      res.on('data', (c) => parts.push(c));
      res.on('end', () => {
        const raw = Buffer.concat(parts);
        let json = null;
        try { json = JSON.parse(raw.toString('utf8')); } catch (e) { /* not JSON */ }
        resolve({ status: res.statusCode, type: res.headers['content-type'] || '', raw, html: raw.toString('utf8'), json });
      });
    });
    req.on('error', reject);
    req.end(body || undefined);
  });
}
const local = (p, o) => ask(`http://127.0.0.1:${svc.port}${p}`, o);
const open = async () => (await call('POST', '/api/keys/open', { body: { for: 'wallpaper' } })).json.url;
const send = (url, picture, type = 'image/jpeg') => ask(url, { method: 'POST', body: picture, type });
/* the service's next events, from now (its answer to the launcher's open request). One said with no request open
 * waits 3 s for the next: each test takes the events it causes, so none is left for the test after it. */
const events = () => call('GET', '/api/events').then((r) => r.json.events);

test.before(async () => {
  process.env.HOMEPLUS_KEYS_HOST = '127.0.0.1';
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-wallpaper-api-'));
  /* Netflix: a streaming service TMDB knows. YouTube: an app with no artwork, which gets what's trending. */
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix,youtube|YouTube');
  svc = await startService(dir, { HOMEPLUS_PREVIEW_TMDB: '1', HOMEPLUS_KEYS_HOST: '127.0.0.1' });
});

test.after(async () => {
  if (svc) await svc.stop();
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('wallpaper api: none to start with, and only the launcher may ask', async () => {
  assert.deepEqual((await call('GET', '/api/wallpaper')).json, { set: false, path: '' });
  assert.equal((await call('GET', '/api/wallpaper', { auth: false })).status, 403);
  assert.equal((await call('POST', '/api/wallpaper', { auth: false, body: { remove: true } })).status, 403);
  assert.equal((await call('GET', '/api/apps')).json.wallpaper, '', 'the app list says so too: the launcher knows before its first page');
  assert.equal((await local('/wallpaper/0123456789abcdef', { token: svc.token })).status, 404);
  assert.equal((await call('GET', '/api/featured?app=youtube')).json.kind, 'trending', 'an app with no artwork: what\'s trending');
});

test('wallpaper api: opened for a wallpaper, the keys page asks for a picture, and its script cuts it', async () => {
  const url = await open();
  assert.match(url, /^http:\/\/127\.0\.0\.1:\d+\/[0-9a-f]{32}$/);
  const page = await ask(url);
  assert.equal(page.status, 200);
  assert.match(page.html, /<title>Home\+ Wallpaper<\/title>/);
  assert.match(page.html, /<input id="file" type="file" accept="image\/\*">/);
  assert.ok(!page.html.includes('name="tmdbKey"'), 'not the keys\' form');
  /* the page's cut(), run by itself as a phone's browser has it: a photo held upright keeps a band across its middle */
  const at = page.html.indexOf('function cut(w, h) {');
  const cut = vm.runInNewContext(`(${page.html.slice(at, page.html.indexOf('\n}', at) + 2)})`, { Math });
  assert.deepEqual(JSON.parse(JSON.stringify(cut(3024, 4032))), { sx: 0, sy: 1165, sw: 3024, sh: 1701, w: 1920, h: 1080 });
  assert.match(page.html, /<noscript>/);
  /* the script, as a browser would read it: it parses, and what it says is text in it, not markup */
  const from = page.html.indexOf('<script>'), to = page.html.lastIndexOf('</script>');
  assert.ok(from >= 0 && to > from, 'the page has its script');
  const script = page.html.slice(from + '<script>'.length, to);
  assert.doesNotThrow(() => new vm.Script(script));
  assert.ok(!script.includes('</'), 'nothing in it ends the script early');
  assert.doesNotMatch(script, /innerHTML/);
  assert.equal((await ask(url.replace(/[0-9a-f]{32}$/, '0'.repeat(32)))).status, 404, 'not at another path');
});

test('wallpaper api: a picture sent to the page is kept, the launcher hears of it, and the page closes', async () => {
  const url = await open(), picture = jpeg(1920, 1080, { fill: 5000 });
  const heard = events();
  const r = await send(url, picture);
  assert.equal(r.status, 200);
  assert.deepEqual(r.json, { ok: true });
  assert.deepEqual(await heard, ['wallpaper']);
  assert.ok(fs.readFileSync(configFile('wallpaper.jpg')).equals(picture), 'beside config.json, as it came');
  const st = (await call('GET', '/api/wallpaper')).json;
  assert.equal(st.set, true);
  assert.match(st.path, /^\/wallpaper\/[0-9a-f]{16}$/);
  assert.equal((await call('GET', '/api/apps')).json.wallpaper, st.path);
  /* the picture itself: to the launcher, by its version */
  const got = await local(st.path, { token: svc.token });
  assert.equal(got.status, 200);
  assert.equal(got.type, 'image/jpeg');
  assert.ok(got.raw.equals(picture));
  assert.equal((await local(st.path)).status, 403, 'not without the token');
  assert.equal((await local(st.path.replace(/.$/, (c) => (c === '0' ? '1' : '0')), { token: svc.token })).status, 404);
  assert.equal((await local(`${st.path}/x`, { token: svc.token })).status, 404);
  await until(async () => !(await call('GET', '/api/keys')).json.open, 3000, 'the page to close');
  await assert.rejects(ask(url), 'the link worked once');
});

test('wallpaper api: with a wallpaper, an app with no artwork shows it, not what\'s trending, until Settings says otherwise', async () => {
  assert.equal((await call('GET', '/api/wallpaper')).json.set, true);
  const youtube = async () => (await call('GET', '/api/featured?app=youtube')).json;
  assert.deepEqual(await youtube(), { kind: '', provider: '', items: [] });
  assert.equal((await call('GET', '/api/featured?app=netflix')).json.kind, 'popular', 'what\'s popular on a service stays');
  let heard = events();
  await call('POST', '/api/prefs', { body: { appsWithoutArtwork: 'trending' } });
  assert.deepEqual(await heard, ['featured'], 'those apps\' Top Shelf changed');
  assert.equal((await youtube()).kind, 'trending');
  heard = events();
  await call('POST', '/api/prefs', { body: { appsWithoutArtwork: 'wallpaper' } });
  assert.deepEqual(await heard, ['featured']);
  assert.equal((await youtube()).items.length, 0);
  /* a pref that's nothing to do with it says nothing */
  const quiet = events();
  await call('POST', '/api/prefs', { body: { clock24: true } });
  assert.equal(await Promise.race([quiet, sleep(300).then(() => 'nothing')]), 'nothing');
  await call('POST', '/api/keys/close'); /* (answers the request left waiting, with no event) */
  await Promise.race([quiet, sleep(300)]);
});

test('wallpaper api: Settings over other apps has its rows, and the choice between it and what\'s trending', async () => {
  const display = async () => (await call('POST', '/api/settings', { body: {} })).json.pages.find((p) => p.id === 'display').rows;
  const rows = await display(), ids = rows.map((r) => r.id);
  assert.deepEqual(ids.slice(-4), ['topShelfDetails', 'wallpaper', 'appsWithoutArtwork', 'inputsRow']);
  const wall = rows.find((r) => r.id === 'wallpaper');
  assert.deepEqual([wall.kind, wall.value, wall.page], ['home', 'On', 'display'], 'its QR code is on Home+\'s own screen');
  let heard = events();
  assert.equal((await call('POST', '/api/overlay', { body: { event: 'open', target: wall.page } })).status, 200, 'OK on it: Home+ is asked for that page');
  assert.deepEqual(await heard, ['display']);
  assert.equal(rows.find((r) => r.id === 'appsWithoutArtwork').value, 'Wallpaper');
  heard = events();
  await call('POST', '/api/settings', { body: { row: 'appsWithoutArtwork' } });
  assert.deepEqual(await heard, ['featured'], 'changed over another app, Home+ hears of it too');
  assert.equal((await display()).find((r) => r.id === 'appsWithoutArtwork').value, 'Trending Now');
  assert.equal((await call('GET', '/api/prefs')).json.appsWithoutArtwork, 'trending');
  assert.equal((await call('POST', '/api/settings', { body: { row: 'wallpaper' } })).status, 500, 'the picture itself isn\'t changed from there');
  heard = events();
  await call('POST', '/api/settings', { body: { row: 'appsWithoutArtwork', dir: -1 } });
  assert.deepEqual(await heard, ['featured']);
  assert.equal((await call('GET', '/api/prefs')).json.appsWithoutArtwork, 'wallpaper');
});

test('wallpaper api: what the page is sent that isn\'t its own script\'s picture is turned down, and it stays open', async () => {
  const before = (await call('GET', '/api/wallpaper')).json;
  const url = await open();
  const no = async (picture, type, status, why) => {
    const r = await send(url, picture, type);
    assert.equal(r.status, status);
    assert.equal(r.json.ok, false);
    assert.match(r.json.error, why);
  };
  await no(jpeg(1280, 720), 'image/png', 415, /JPEG/);
  await no(jpeg(1280, 720), 'application/x-www-form-urlencoded', 415, /JPEG/);
  await no(Buffer.from('\x89PNG\r\n\x1a\n and so on', 'latin1'), 'image/jpeg', 400, /JPEG/);
  await no(jpeg(4032, 3024), 'image/jpeg', 400, /too large/);
  await no(jpeg(1920, 1080, { fill: MAX_BYTES }), 'image/jpeg', 413, /too large/);
  assert.equal((await send(url, Buffer.alloc(0))).status, 400);
  assert.deepEqual((await call('GET', '/api/wallpaper')).json, before, 'the one there stays');
  assert.equal((await ask(url)).status, 200, 'and the page, for another try');
  /* another picture, with a type as a browser may write it */
  const second = jpeg(1280, 720, { fill: 777 }), heard = events();
  assert.deepEqual((await send(url, second, 'image/jpeg; charset=binary')).json, { ok: true });
  assert.deepEqual(await heard, ['wallpaper']);
  const after = (await call('GET', '/api/wallpaper')).json;
  assert.notEqual(after.path, before.path, 'a new picture is a new address');
  assert.equal((await local(before.path, { token: svc.token })).status, 404, 'and the one before answers nothing');
  assert.ok((await local(after.path, { token: svc.token })).raw.equals(second));
  await until(async () => !(await call('GET', '/api/keys')).json.open, 3000, 'the page to close');
});

test('wallpaper api: a picture still on its way when the TV opens the page for something else isn\'t kept', async () => {
  const before = (await call('GET', '/api/wallpaper')).json;
  const url = await open(), picture = jpeg(1920, 1080, { fill: 4000 });
  /* half of it, then the TV asks for the keys' page (the same link), then the rest */
  const answer = new Promise((resolve, reject) => {
    const req = http.request(url, { method: 'POST', headers: { 'Content-Type': 'image/jpeg', 'Content-Length': picture.length } }, (res) => {
      res.resume();
      res.on('end', () => resolve(res.statusCode));
    });
    req.on('error', reject);
    req.write(picture.slice(0, 2000));
    sleep(150).then(() => call('POST', '/api/keys/open', { body: {} })).then(() => req.end(picture.slice(2000)), reject);
  });
  assert.equal(await answer, 404);
  assert.deepEqual((await call('GET', '/api/wallpaper')).json, before);
  assert.match((await ask(url)).html, /name="tmdbKey"/, 'the page is the keys\' now');
  /* and one sent to a page the TV has closed reaches no one */
  await call('POST', '/api/keys/close');
  await assert.rejects(send(url, picture));
  assert.deepEqual((await call('GET', '/api/wallpaper')).json, before);
});

test('wallpaper api: removed, it\'s gone from the TV, and those apps show what\'s trending again', async () => {
  const st = (await call('GET', '/api/wallpaper')).json;
  assert.deepEqual((await call('POST', '/api/wallpaper', { body: {} })).json, st, 'not without being asked to');
  const heard = events();
  assert.deepEqual((await call('POST', '/api/wallpaper', { body: { remove: true } })).json, { set: false, path: '' });
  assert.deepEqual(await heard, ['wallpaper']);
  assert.ok(!fs.existsSync(configFile('wallpaper.jpg')));
  assert.equal((await local(st.path, { token: svc.token })).status, 404);
  assert.equal((await call('GET', '/api/apps')).json.wallpaper, '');
  assert.equal((await call('GET', '/api/featured?app=youtube')).json.kind, 'trending');
  const rows = (await call('POST', '/api/settings', { body: {} })).json.pages.find((p) => p.id === 'display').rows;
  assert.equal(rows.find((r) => r.id === 'wallpaper').value, 'Off');
  assert.ok(!rows.some((r) => r.id === 'appsWithoutArtwork'), 'nothing to choose between');
  /* removed again: nothing to say */
  const quiet = events();
  await call('POST', '/api/wallpaper', { body: { remove: true } });
  assert.equal(await Promise.race([quiet, sleep(300).then(() => 'nothing')]), 'nothing');
});
