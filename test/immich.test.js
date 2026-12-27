/* The wallpaper from an Immich album: the real service with a stand-in Immich (tools/native-preview/immich.js), from the
 * share link a phone sends to the page, through the pictures one after another, to what's left once it's gone. The
 * module's own tests, with every way it can go wrong or late, are in service/test/immich_test.c. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const vm = require('vm');
const { startService, mockServer, until, jpeg, ask } = require('./helpers');
const { gate } = require('./held');
const standIn = require('../tools/native-preview/immich');

const KEY = 'aVeryLong-Share_Key0123456789', DAY = 24 * 60 * 60 * 1000;
const photo = (id, month, ratio, w, h, more) => Object.assign({ id, month, ratio, jpeg: jpeg(w, h, { fill: 3000 + id.charCodeAt(0) }) }, more);
const album = {
  key: KEY, slug: 'our walls', name: 'Summer <by> the "lake"',
  photos: [photo('lake', '2026-07-01', 1.333, 1920, 1440), photo('door', '2026-07-01', 0.75, 1440, 1920),
    photo('clip', '2026-07-01', 1.778, 2560, 1440, { video: true }), photo('hill', '2026-05-01', 1.778, 2560, 1440), photo('road', '2025-12-01', 1.5, 2160, 1440)]
};
const LANDSCAPES = ['hill', 'lake', 'road'];

let immich, held, svc, dir, env;
const addresses = []; /* every one the stand-in had */
const server = async () => {
  immich = await mockServer(async (req, url) => {
    if (held) await held.at(url.pathname);
    return standIn(album)(url);
  });
  addresses.push(immich.base.slice('http://'.length));
};
const call = (...args) => svc.call(...args);
const configFile = (name) => path.join(dir, 'config', name);
const config = () => JSON.parse(fs.readFileSync(configFile('config.json'), 'utf8'));
const wallpaper = async () => (await call('GET', '/api/wallpaper')).json;
const events = () => call('GET', '/api/events').then((r) => r.json.events);
const open = async () => (await call('POST', '/api/keys/open', { body: { for: 'wallpaper' } })).json.url;
/* the album's form, as a browser sends it by itself */
const send = (url, link) => ask(url, { method: 'POST', type: 'application/x-www-form-urlencoded', body: Buffer.from(new URLSearchParams({ immichLink: link }).toString()) });
const display = async () => (await call('POST', '/api/settings', { body: {} })).json.pages.find((p) => p.id === 'display').rows;
/* which photo is on the TV, by its bytes */
const onShow = async () => {
  const got = await ask(`http://127.0.0.1:${svc.port}${(await wallpaper()).path}`, { token: svc.token });
  assert.equal(got.status, 200);
  return album.photos.find((f) => f.jpeg.equals(got.raw)).id;
};

test.before(async () => {
  await server();
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-immich-api-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'youtube|YouTube');
  env = { HOMEPLUS_KEYS_HOST: '127.0.0.1', HOMEPLUS_IMMICH_START_MS: '100', HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' };
  svc = await startService(dir, env);
});

test.after(async () => {
  if (svc) await svc.stop();
  if (immich) await immich.close();
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('immich: without an album nothing says so, and there\'s no next picture', async () => {
  assert.deepEqual(await wallpaper(), { set: false, path: '' });
  assert.ok(!('wallpaperAlbum' in (await call('GET', '/api/apps')).json));
  assert.ok(!(await display()).some((r) => r.id === 'wallpaperEvery'));
  assert.equal((await call('POST', '/api/wallpaper', { body: { next: true } })).status, 500);
  assert.equal((await call('POST', '/api/wallpaper', { auth: false, body: { next: true } })).status, 403);
});

test('immich: the page\'s button says when the TV is looking, and works again if the browser goes back to the page as it was left', async () => {
  const { html } = await ask(await open());
  const parts = {}, window = {}, document = { getElementById: (id) => parts[id] || (parts[id] = { textContent: `(${id})` }) };
  vm.runInNewContext(html.slice(html.indexOf('<script>') + '<script>'.length, html.lastIndexOf('</script>')), { window, document });
  const button = () => [parts.use.textContent, !!parts.use.disabled];
  assert.deepEqual(button(), ['(use)', false]);
  parts.album.onsubmit();
  assert.deepEqual(button(), ['Checking…', true]);
  window.onpageshow(); /* (Safari's Back) */
  assert.deepEqual(button(), ['(use)', false]);
});

test('immich: a link that\'s no use is turned down on the phone, with the reason and the link beside it', async () => {
  const url = await open();
  const page = await ask(url);
  assert.match(page.html, /<form id="album" method="post" action="#album">/);
  for (const [link, why] of [
    ['https://photos.example.com/albums/1', 'That isn’t the share link of an Immich album'],
    [`${immich.base}/share/locked`, 'That share link has a password. Home+ needs one without.'],
    [`${immich.base}/share/single`, 'That link shares single photos. Home+ needs one for an album.'],
    [`${immich.base}/share/nobody"s`, 'That share link has expired, or was deleted'],
    [`${immich.base}/elsewhere/share/${KEY}`, 'That server doesn’t answer as Immich does']
  ]) {
    const r = await send(url, link);
    assert.equal(r.status, 200);
    const form = r.html.slice(r.html.indexOf('<form id="album"'));
    assert.ok(form.includes(`<p class="err">${why}</p>`), `${link}: ${why}`);
    assert.ok(form.includes(` value="${link.replace(/"/g, '&quot;')}" `), 'the link is still in its field');
  }
  assert.deepEqual(await wallpaper(), { set: false, path: '' });
  assert.ok(!fs.existsSync(configFile('config.json')) || !config().immich, 'nothing of them is kept');
  assert.equal((await ask(url)).status, 200, 'the page stays for another try');
  await call('POST', '/api/keys/close');
});

test('immich: an album\'s link brings its first picture, and the launcher hears of both', async () => {
  const url = await open(), heard = events();
  const r = await send(url, ` ${immich.base}/share/${KEY}\n`);
  assert.equal(r.status, 200);
  assert.match(r.html, /<p class="ok">Wallpaper saved. It’s on your TV now.<\/p>/);
  assert.ok(!r.html.includes('<form'), 'nothing more to fill in');
  assert.deepEqual(await heard, ['wallpaper']);
  const st = await wallpaper();
  assert.deepEqual(Object.keys(st).sort(), ['album', 'path', 'set']);
  assert.deepEqual([st.set, st.album], [true, album.name]);
  const apps = (await call('GET', '/api/apps')).json;
  assert.deepEqual([apps.wallpaper, apps.wallpaperAlbum], [st.path, album.name]);
  assert.ok(LANDSCAPES.includes(await onShow()));
  const kept = config().immich;
  assert.deepEqual(Object.keys(kept).sort(), ['album', 'asset', 'at', 'changed', 'key', 'name', 'server']);
  assert.deepEqual([kept.server, kept.key, kept.asset], [immich.base, KEY, await onShow()]);
  if (process.platform !== 'win32') assert.equal(fs.statSync(configFile('config.json')).mode & 0o077, 0, 'the link is nobody else\'s to read');
  const again = events();
  assert.equal((await call('POST', '/api/wallpaper', { body: { next: true } })).status, 200, 'the next one at once, with the page about to close');
  assert.notEqual((await wallpaper()).path, st.path);
  assert.deepEqual(await again, ['wallpaper']);
  await until(async () => !(await call('GET', '/api/keys')).json.open, 3000, 'the page to close');
});

test('immich: the next picture is another each time, until all have been', async () => {
  const seen = [await onShow()];
  for (let i = 0; i < 5; i++) {
    const before = await wallpaper(), heard = events();
    const r = await call('POST', '/api/wallpaper', { body: { next: true } });
    assert.equal(r.status, 200);
    assert.notEqual(r.json.path, before.path);
    assert.deepEqual(r.json, await wallpaper(), 'answered once it\'s there');
    assert.deepEqual(await heard, ['wallpaper']);
    seen.push(await onShow());
  }
  assert.deepEqual(seen.slice(0, 3).sort(), LANDSCAPES);
  assert.deepEqual(seen.slice(3), seen.slice(0, 3), 'and round again');
  assert.ok(immich.hits.every((h) => h.method === 'GET'), 'it only ever reads');
});

test('immich: a page the phone opens for something else doesn\'t stop the picture that was asked for', async () => {
  const before = await wallpaper();
  held = gate('/api/shared-links/me');
  const next = call('POST', '/api/wallpaper', { body: { next: true } });
  await held.reached;
  assert.equal((await call('POST', '/api/keys/open', { body: {} })).status, 200);
  held.open();
  const r = await next;
  held = null;
  assert.deepEqual([r.status, r.json.errorText], [200, undefined]);
  assert.notEqual((await wallpaper()).path, before.path);
  await call('POST', '/api/keys/close');
});

test('immich: while config.json can\'t be written, nothing takes the album\'s place', async () => {
  const before = await wallpaper(), url = await open(), file = configFile('config.json');
  fs.renameSync(file, `${file}.away`);
  fs.mkdirSync(file); /* (root writes to a file nobody may write to, but not to a folder) */
  let sent, removed;
  try {
    sent = await ask(url, { method: 'POST', body: jpeg(1280, 720, { fill: 50 }), type: 'image/jpeg' });
    removed = await call('POST', '/api/wallpaper', { body: { remove: true } });
  } finally {
    fs.rmdirSync(file);
    fs.renameSync(`${file}.away`, file);
  }
  assert.deepEqual([sent.status, sent.json.error], [400, 'config.json can\'t be written'], 'the phone is told');
  assert.equal(removed.status, 500, 'and the launcher');
  assert.deepEqual(await wallpaper(), before, 'the picture is the album\'s still');
  await call('POST', '/api/keys/close');
});

test('immich: Settings over other apps has how often, and it\'s kept', async () => {
  const row = async () => (await display()).find((r) => r.id === 'wallpaperEvery');
  const ids = (await display()).map((r) => r.id);
  assert.equal(ids[ids.indexOf('wallpaper') + 1], 'wallpaperEvery');
  assert.deepEqual([(await row()).kind, (await row()).label, (await row()).value], ['step', 'New Picture', 'Every Day']);
  for (const [minutes, value] of [[15, 'Every 15 Minutes'], [60, 'Every Hour']]) {
    assert.equal((await call('POST', '/api/settings', { body: { row: 'wallpaperEvery' } })).status, 200);
    assert.equal((await call('GET', '/api/prefs')).json.wallpaperMinutes, minutes);
    assert.equal((await row()).value, value);
  }
  assert.equal((await call('POST', '/api/settings', { body: { row: 'wallpaperEvery', dir: -1 } })).status, 200);
  assert.equal((await row()).value, 'Every 15 Minutes');
});

test('immich: a change that came due while the service was off is made once it starts, by itself', async () => {
  const before = await onShow();
  await svc.stop();
  const cfg = config();
  cfg.immich.changed = Date.now() - 2 * DAY;
  delete cfg.prefs.wallpaperMinutes;
  fs.writeFileSync(configFile('config.json'), JSON.stringify(cfg));
  svc = await startService(dir, env);
  await until(async () => config().immich.asset !== before, 5000, 'another picture');
  assert.ok(Date.now() - config().immich.changed < 60000);
  assert.equal(await onShow(), config().immich.asset);
  assert.equal((await wallpaper()).album, album.name);
});

test('immich: with the server gone the picture stays, and Next Picture says why there\'s no other', async () => {
  const before = await wallpaper(), route = album.key;
  album.key = 'another'; /* (the link was deleted) */
  let r = await call('POST', '/api/wallpaper', { body: { next: true } });
  assert.deepEqual([r.status, r.json.errorText], [500, 'That share link has expired, or was deleted']);
  album.key = route;
  await immich.close();
  r = await call('POST', '/api/wallpaper', { body: { next: true } });
  assert.deepEqual([r.status, r.json.errorText], [500, 'Home+ couldn’t reach that server']);
  assert.deepEqual(await wallpaper(), before);
  await server();
});

test('immich: a picture from the phone takes the album\'s place, and an album a picture\'s', async () => {
  let url = await open();
  const own = jpeg(1280, 720, { fill: 99 });
  assert.deepEqual((await ask(url, { method: 'POST', body: own, type: 'image/jpeg' })).json, { ok: true });
  assert.deepEqual(Object.keys(await wallpaper()).sort(), ['path', 'set'], 'no album any more');
  assert.ok(!config().immich);
  assert.ok(!(await display()).some((r) => r.id === 'wallpaperEvery'));
  await until(async () => !(await call('GET', '/api/keys')).json.open, 3000, 'the page to close');

  url = await open();
  assert.match((await send(url, `${immich.base}/s/our%20walls`)).html, /Wallpaper saved/, 'by a link with a name');
  assert.deepEqual([config().immich.slug, 'key' in config().immich], ['our walls', false]);
  assert.ok(LANDSCAPES.includes(await onShow()));
});

test('immich: removed, the album is forgotten with its picture', async () => {
  assert.deepEqual((await call('POST', '/api/wallpaper', { body: { remove: true } })).json, { set: false, path: '' });
  assert.ok(!config().immich);
  assert.ok(!fs.existsSync(configFile('wallpaper.jpg')));
  assert.equal((await call('POST', '/api/wallpaper', { body: { next: true } })).status, 500);
});

test('immich: nothing of the link, the server or the album is in the log', () => {
  const log = fs.readFileSync(path.join(dir, 'service.log'), 'utf8') + fs.readFileSync(path.join(dir, 'service.log.1'), 'utf8');
  assert.match(log, /immich: no new picture/);
  assert.equal(addresses.length, 2);
  for (const secret of [KEY, 'our walls', 'our%20walls', ...addresses, 'lake', 'share/']) assert.ok(!log.includes(secret), secret);
});
