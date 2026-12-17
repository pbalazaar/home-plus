/* The wallpaper: a picture of the owner's own behind apps with no artwork (service/wallpaper.js), sent from a
 * phone through the keys page. The module by itself, then the real service: its routes, the page and the picture
 * a phone sends to it, and what an app with no artwork is given for its Top Shelf with one. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const vm = require('vm');
const { startService, sleep, until } = require('./helpers');
const { URL } = require('url');
const { requestOptions } = require('../service/net');
const { rmSync } = require('../service/remove');
const createWallpaper = require('../service/wallpaper');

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

const tmp = (t, name) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), `homeplus-${name}-`));
  t.after(() => rmSync(dir, { recursive: true, force: true, maxRetries: 5 }));
  return dir;
};

function module_(t) {
  const dir = tmp(t, 'wallpaper'), said = [];
  const make = () => createWallpaper({ dir: () => dir, log: () => {}, changed: () => said.push('changed'),
    writeFile: (p, data, mode) => fs.writeFileSync(p, data, { mode }) });
  return { dir, said, make, w: make() };
}

test('wallpaper: a JPEG\'s size is read from its own header, and only the kinds the launcher opens count', () => {
  const { size } = createWallpaper;
  assert.deepEqual(size(jpeg(1920, 1080)), { w: 1920, h: 1080 });
  assert.deepEqual(size(jpeg(1280, 720, { marker: 0xc2 })), { w: 1280, h: 720 }, 'progressive');
  assert.deepEqual(size(jpeg(640, 360, { marker: 0xc1 })), { w: 640, h: 360 }, 'extended sequential');
  assert.deepEqual(size(jpeg(800, 450, { parts: 1 })), { w: 800, h: 450 }, 'grey');
  assert.equal(size(jpeg(800, 450, { marker: 0xc3 })), null, 'lossless');
  assert.equal(size(jpeg(800, 450, { marker: 0xc9 })), null, 'arithmetic coding');
  assert.equal(size(jpeg(800, 450, { bits: 12 })), null, '12 bits a sample');
  assert.equal(size(jpeg(800, 450, { parts: 4 })), null, 'CMYK');
  assert.equal(size(jpeg(0, 450)), null);
  assert.equal(size(jpeg(800, 0)), null);
  assert.equal(size(jpeg(800, 450, { end: [] })), null, 'cut short: no end marker');
  assert.equal(size(jpeg(800, 450).slice(0, 30)), null);
  assert.equal(size(Buffer.from('89504e470d0a1a0a0000000d49484452', 'hex')), null, 'a PNG');
  assert.equal(size(Buffer.from('<html>\xff\xd9', 'latin1')), null);
  assert.equal(size(Buffer.alloc(0)), null);
  assert.equal(size('a string'), null);
  /* a frame header after the picture's data began isn't one; nor one a segment's length runs past */
  const noFrame = Buffer.concat([Buffer.from([0xff, 0xd8, 0xff, 0xda, 0x00, 0x02]), jpeg(800, 450).slice(2)]);
  assert.equal(size(noFrame), null);
  assert.equal(size(Buffer.from([0xff, 0xd8, 0xff, 0xe0, 0xff, 0xff, 0x00, 0xff, 0xd9])), null);
});

test('wallpaper: a picture is cut around its middle to the screen\'s shape, and never made larger', () => {
  const { cut } = createWallpaper;
  assert.deepEqual(cut(1920, 1080), { sx: 0, sy: 0, sw: 1920, sh: 1080, w: 1920, h: 1080 });
  assert.deepEqual(cut(4032, 3024), { sx: 0, sy: 378, sw: 4032, sh: 2268, w: 1920, h: 1080 }, 'a phone\'s photo, held sideways');
  assert.deepEqual(cut(3024, 4032), { sx: 0, sy: 1165, sw: 3024, sh: 1701, w: 1920, h: 1080 }, 'and upright: a band across its middle');
  assert.deepEqual(cut(8064, 6048), { sx: 0, sy: 756, sw: 8064, sh: 4536, w: 1920, h: 1080 }, '48 megapixels');
  assert.deepEqual(cut(5000, 1000), { sx: 1611, sy: 0, sw: 1778, sh: 1000, w: 1778, h: 1000 }, 'a panorama: its middle, at its own height');
  assert.deepEqual(cut(1280, 720), { sx: 0, sy: 0, sw: 1280, sh: 720, w: 1280, h: 720 }, 'a small one stays small');
  assert.deepEqual(cut(1000, 1000), { sx: 0, sy: 218, sw: 1000, sh: 563, w: 1000, h: 563 });
  assert.equal(cut(600, 600), null, 'too small for a TV');
  assert.equal(cut(640, 300), null);
  assert.equal(cut(0, 0), null);
  assert.equal(cut(NaN, 1080), null);
  for (const [w, h] of [[1921, 1081], [3840, 2160], [2000, 1125], [1919, 1079], [7, 100000], [100000, 7], [4096, 2304]]) {
    const c = cut(w, h);
    if (!c) continue;
    assert.ok(c.w <= 1920 && c.h <= 1080 && c.w <= c.sw && c.h <= c.sh, `${w}x${h}: no larger than the screen, or than itself`);
    assert.ok(c.sx >= 0 && c.sy >= 0 && c.sx + c.sw <= w && c.sy + c.sh <= h, `${w}x${h}: inside the picture`);
    assert.ok(Math.abs(c.sw / c.sh - 16 / 9) < 0.01, `${w}x${h}: the screen's shape`);
  }
});

test('wallpaper: the function the page gets is the one tested here, and stands by itself', () => {
  const alone = vm.runInNewContext(`(${createWallpaper.cut.toString()})`, { Math }); /* (as a phone's browser has it: nothing of the service's) */
  assert.deepEqual(JSON.parse(JSON.stringify(alone(3024, 4032))), { sx: 0, sy: 1165, sw: 3024, sh: 1701, w: 1920, h: 1080 });
  assert.doesNotMatch(createWallpaper.cut.toString(), /=>|\bconst\b|\blet\b|`/, 'nothing an old phone\'s browser lacks');
});

test('wallpaper: with none, there\'s none to give', (t) => {
  const { w, said } = module_(t);
  assert.deepEqual(w.status(), { set: false, path: '' });
  assert.equal(w.read('0123456789abcdef'), null);
  assert.equal(w.read(''), null);
  assert.deepEqual(w.remove(), { set: false, path: '' });
  assert.deepEqual(said, [], 'nothing changed');
});

test('wallpaper: one saved is kept as it came, root\'s only, under a version of its own', { skip: process.platform === 'win32' && 'file modes are POSIX' }, (t) => {
  const { w, dir, said, make } = module_(t);
  const first = jpeg(1920, 1080), st = w.save(first);
  assert.match(st.path, /^\/wallpaper\/[0-9a-f]{16}$/);
  assert.equal(st.set, true);
  assert.deepEqual(said, ['changed']);
  assert.deepEqual(fs.readdirSync(dir), ['wallpaper.jpg']);
  assert.ok(fs.readFileSync(path.join(dir, 'wallpaper.jpg')).equals(first));
  assert.equal(fs.statSync(path.join(dir, 'wallpaper.jpg')).mode & 0o777, 0o600);
  const v = st.path.split('/')[2];
  assert.ok(w.read(v).equals(first));
  assert.deepEqual(make().status(), st, 'a service started again finds it, under the same version');
  /* another picture: another address, and the one before answers nothing */
  const second = jpeg(1280, 720, { fill: 99 }), st2 = w.save(second);
  assert.notEqual(st2.path, st.path);
  assert.equal(w.read(v), null);
  assert.ok(w.read(st2.path.split('/')[2]).equals(second));
  assert.deepEqual(w.remove(), { set: false, path: '' });
  assert.deepEqual(fs.readdirSync(dir), []);
  assert.deepEqual(said, ['changed', 'changed', 'changed']);
  assert.equal(w.read(st2.path.split('/')[2]), null);
});

test('wallpaper: what isn\'t a JPEG the size of the screen or smaller is turned down, and the one there stays', (t) => {
  const { w, said } = module_(t);
  const kept = w.save(jpeg(1920, 1080));
  const turnedDown = (buf, why) => assert.throws(() => w.save(buf), (e) => { assert.match(e.message, why); assert.equal(typeof e.english, 'string', 'said on the phone, in its language'); return true; });
  turnedDown(jpeg(1921, 1080), /too large/);
  turnedDown(jpeg(1920, 1081), /too large/);
  turnedDown(jpeg(4032, 3024), /too large/);
  turnedDown(jpeg(1920, 1080, { fill: createWallpaper.MAX_BYTES }), /too large/);
  turnedDown(Buffer.from('GIF89a'), /JPEG/);
  turnedDown(jpeg(1920, 1080, { marker: 0xc9 }), /JPEG/);
  turnedDown(jpeg(1920, 1080, { end: [] }), /JPEG/);
  turnedDown(Buffer.alloc(0), /No picture/);
  turnedDown('a string', /No picture/);
  assert.deepEqual(w.status(), kept);
  assert.deepEqual(said, ['changed']);
});

test('wallpaper: a file in its place that isn\'t one counts as none, and is never handed out', (t) => {
  const { dir, make } = module_(t);
  fs.writeFileSync(path.join(dir, 'wallpaper.jpg'), 'not a picture');
  assert.deepEqual(make().status(), { set: false, path: '' });
  fs.writeFileSync(path.join(dir, 'wallpaper.jpg'), jpeg(4032, 3024));
  assert.deepEqual(make().status(), { set: false, path: '' }, 'nor one larger than the screen');
  /* changed under a running service: its version no longer names what's there */
  fs.writeFileSync(path.join(dir, 'wallpaper.jpg'), jpeg(1920, 1080));
  const w = make(), v = w.status().path.split('/')[2];
  assert.match(v, /^[0-9a-f]{16}$/);
  fs.writeFileSync(path.join(dir, 'wallpaper.jpg'), jpeg(1280, 720));
  assert.equal(w.read(v), null, 'another picture than the version asked for');
  fs.unlinkSync(path.join(dir, 'wallpaper.jpg'));
  assert.equal(w.read(v), null);
  assert.deepEqual(w.status(), { set: false, path: '' });
});

/* ---- the real service ---- */

let svc, dir;
const call = (...args) => svc.call(...args);
const configFile = (name) => path.join(dir, 'config', name);

/* a request as a phone's browser makes it (no token: the page's address is its key) */
function ask(url, { method = 'GET', body, type, token } = {}) {
  return new Promise((resolve, reject) => {
    const headers = Object.assign({}, type ? { 'Content-Type': type } : {}, body ? { 'Content-Length': body.length } : {}, token ? { 'X-Homeplus-Token': token } : {});
    const req = http.request(requestOptions(url, { method, headers }), (res) => {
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
  rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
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
  assert.ok(page.html.includes(createWallpaper.cut.toString()), 'the service\'s own cut, as it is');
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
  await no(jpeg(1920, 1080, { fill: createWallpaper.MAX_BYTES }), 'image/jpeg', 413, /too large/);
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
    const req = http.request(requestOptions(url, { method: 'POST', headers: { 'Content-Type': 'image/jpeg', 'Content-Length': picture.length } }), (res) => {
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
