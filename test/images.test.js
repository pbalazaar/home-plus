/* The image proxy (/img/<key>): pictures from Stremio's addons, Jellyfin and Plex servers and TMDB
 * come through the service, which runs as root on the TV, so it takes only so much of them: up to
 * 8 MB, from a server that keeps sending, and only from another server, not the TV itself (nor
 * redirected to it).
 * The real service, with the mock Stremio titles' pictures on a server of the test's. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const net = require('net');
const { mockServer, startService, until } = require('./helpers');

const BIG = 9 * 1024 * 1024; /* more than a picture may be */
let svc, dir, art, pics;

test.before(async () => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-images-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'stremio|Stremio');
  art = await mockServer((req, url) => { /* title i's picture is /i */
    switch (url.pathname) {
      case '/0': return { body: Buffer.alloc(BIG), type: 'image/jpeg' }; /* too big, without saying so */
      case '/1': return { body: Buffer.alloc(BIG), type: 'image/jpeg', headers: { 'Content-Length': BIG } }; /* too big, and says so */
      case '/2': return { hang: true };
      case '/3': return { status: 302, body: '', headers: { Location: `${art.base}/x` } }; /* to the TV itself */
      case '/4': return { body: 'a picture', type: 'image/jpeg' };
      case '/x': return { body: 'one of the TV\'s own services', type: 'text/plain' };
    }
  });
  svc = await startService(dir, { HOMEPLUS_PREVIEW_ART: art.base, HOMEPLUS_FETCH_TIMEOUT_MS: '500' });
  const items = (await svc.call('GET', '/api/continue')).json.items;
  pics = Object.fromEntries(items.map((it) => [it.id.slice(-1), it.background])); /* tt000000<i> */
});

test.after(async () => {
  if (svc) await svc.stop();
  if (art) await art.close();
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

/* a picture, as the launcher asks for it (of service s): its status, how much of it came, whether all of
 * it did, and how long it took; given up on after 10 s (status -1) */
function get(p, s = svc) {
  return new Promise((resolve) => {
    const t = Date.now();
    let bytes = 0, req = null;
    const done = (status, whole) => { clearTimeout(limit); resolve({ status, bytes, whole, ms: Date.now() - t }); };
    const limit = setTimeout(() => { done(-1, false); req.destroy(); }, 10000);
    req = http.get({ host: '127.0.0.1', port: s.port, path: p, headers: { 'X-Homeplus-Token': s.token } }, (res) => {
      res.on('data', (c) => { bytes += c.length; });
      for (const e of ['end', 'aborted', 'error', 'close']) res.on(e, () => done(res.statusCode, res.complete)); /* (cut short: not 'end') */
    }).on('error', () => done(0, false));
  });
}
const kept = (p) => path.join(dir, 'config', 'images', p.slice('/img/'.length));

test('images: a picture within the limits comes through, and is kept for next time', async () => {
  const r = await get(pics[4]);
  assert.equal(r.status, 200);
  assert.equal(r.bytes, 'a picture'.length);
  await until(() => fs.existsSync(kept(pics[4])), 5000, 'the picture to be kept');
});

test('images: each has a key of its own, whatever the TV\'s OpenSSL settings ask for', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-images-openssl-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'stremio|Stremio');
  /* a firmware's /etc/ssl/openssl.cnf that asks for FIPS's algorithms, which the service hasn't got (OPENSSL_CONF: its place) */
  const conf = path.join(d, 'openssl.cnf');
  fs.writeFileSync(conf, 'openssl_conf = init\n[init]\nalg_section = evp\n[evp]\ndefault_properties = fips=yes\n');
  const s = await startService(d, { HOMEPLUS_PREVIEW_ART: art.base, OPENSSL_CONF: conf });
  try {
    const keys = (await s.call('GET', '/api/continue')).json.items.map((it) => it.background);
    assert.deepEqual(keys, Object.values(pics), 'the keys they have without it');
    assert.equal(new Set(keys).size, 5);
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('recommendation artwork: larger images load on demand and a failed upgrade keeps the thumbnail', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-recommendation-art-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'amazon|Prime Video');
  const prime = '/images/S/pv-target-images/';
  const server = await mockServer((req, url) => {
    const p = url.pathname;
    if (p === prime + 'first._FMjpg_._UR1920,1080_.jpg') return { body: 'large artwork', type: 'image/jpeg' };
    if (p === prime + 'second._FMjpg_._UR480,270_.jpg') return { body: 'thumbnail', type: 'image/jpeg' };
  });
  let s;
  try {
    s = await startService(d, { HOMEPLUS_PREVIEW_RECOMMENDATIONS: 'artwork', HOMEPLUS_PREVIEW_HTTPS: server.base });
    const { json } = await s.call('GET', '/api/featured?app=amazon');
    assert.equal(server.hits.length, 0, 'fetch only artwork requested by the launcher');
    assert.equal(json.kind, 'recommendations');
    assert.ok(json.items.every((it) => /^\/img\/[a-f0-9]{16}$/.test(it.background) && !('backgroundFallback' in it)));
    const [large, small] = await Promise.all(json.items.map((it) => get(it.background, s)));
    assert.deepEqual([large.status, large.bytes], [200, 'large artwork'.length]);
    assert.deepEqual([small.status, small.bytes], [200, 'thumbnail'.length]);
    const kept = path.join(d, 'config', 'images', json.items[0].background.slice('/img/'.length));
    await until(() => fs.existsSync(kept));
    assert.equal(fs.readFileSync(kept, 'utf8'), 'large artwork');
    assert.equal(fs.existsSync(path.join(d, 'config', 'images', json.items[1].background.slice('/img/'.length))), false);
  } finally {
    if (s) await s.stop();
    await server.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('images: one over 8 MB isn\'t passed on whole, nor kept', async () => {
  const r = await get(pics[0]); /* its size comes out as it comes: cut short past 8 MB */
  assert.ok(r.status !== 200 || r.bytes < BIG, `${r.status}, ${r.bytes} bytes`);
  assert.equal((await get(pics[1])).status, 502, 'one that says its size up front is refused before it comes');
  const images = path.join(dir, 'config', 'images');
  await until(() => !fs.readdirSync(images).some((f) => f.endsWith('.part')), 5000, 'what came of them to go');
  assert.equal(fs.existsSync(kept(pics[0])), false);
  assert.equal(fs.existsSync(kept(pics[1])), false);
});

test('images: a server that never answers is given up on', async () => {
  const r = await get(pics[2]); /* HOMEPLUS_FETCH_TIMEOUT_MS: 500 ms here (15 s on the TV) */
  assert.equal(r.status, 503, 'not now: the launcher asks again');
  assert.ok(r.ms < 2000, `it took ${r.ms} ms`);
});

test('images: a server that trickles a picture in is given up on at its deadline, and nothing of it is kept', async () => {
  let hungUp = false;
  const slow = http.createServer((req, res) => { /* a byte every 50 ms: never quiet for long, never done */
    res.writeHead(200, { 'Content-Type': 'image/jpeg' });
    const tick = setInterval(() => res.write('x'), 50);
    res.on('close', () => { clearInterval(tick); hungUp = true; });
  });
  await new Promise((resolve) => slow.listen(0, '127.0.0.1', resolve));
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-images-slow-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'stremio|Stremio');
  const s = await startService(d, { HOMEPLUS_PREVIEW_ART: `http://127.0.0.1:${slow.address().port}`,
    HOMEPLUS_FETCH_TIMEOUT_MS: '500', HOMEPLUS_FETCH_DEADLINE_MS: '1000' }); /* (on the TV: 15 s and 30 s) */
  try {
    const pic = (await s.call('GET', '/api/continue')).json.items.find((it) => it.id.endsWith('4')).background;
    const r = await get(pic, s);
    assert.equal(r.whole, false, 'it was passed on as if whole');
    assert.ok(r.ms >= 900 && r.ms < 3000, `cut short after ${r.ms} ms (its deadline: 1 s)`);
    await until(() => hungUp, 3000, 'the picture\'s server to be hung up on');
    const images = path.join(d, 'config', 'images');
    await until(() => !fs.existsSync(images) || !fs.readdirSync(images).length, 3000, 'what came of it to go');
  } finally {
    await s.stop();
    slow.closeAllConnections();
    await new Promise((resolve) => slow.close(resolve));
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

/* as the launcher asks, over HTTP/1.0: what came, and how it ended (an error's code, or '' for a plain end) */
function get10(p, s) {
  return new Promise((resolve) => {
    const got = [];
    let error = '';
    const k = net.connect(s.port, '127.0.0.1', () => k.write(`GET ${p} HTTP/1.0\r\nHost: 127.0.0.1\r\nX-Homeplus-Token: ${s.token}\r\n\r\n`));
    k.on('data', (c) => got.push(c)).on('error', (e) => { error = e.code; }).on('close', () => {
      const all = Buffer.concat(got).toString('latin1'), end = all.indexOf('\r\n\r\n');
      const said = /content-length: (\d+)/i.exec(all.slice(0, end));
      resolve({ status: Number(all.split(' ')[1]), said: said && Number(said[1]), bytes: all.length - end - 4, error });
    });
  });
}

test('images: one whose server hangs up halfway doesn\'t look whole to the launcher, nor is it kept; one too large is fetched once', async () => {
  let big = 0;
  const half = http.createServer((req, res) => {
    if (req.url === '/2') { big++; res.writeHead(200, { 'Content-Type': 'image/jpeg' }); res.end(Buffer.alloc(BIG)); return; }
    res.writeHead(200, Object.assign({ 'Content-Type': 'image/jpeg' }, req.url === '/0' ? { 'Content-Length': 2000 } : {})); /* (/1: it doesn't say) */
    res.write(Buffer.alloc(1000));
    setTimeout(() => res.destroy(), 200);
  });
  await new Promise((resolve) => half.listen(0, '127.0.0.1', resolve));
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-images-half-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'stremio|Stremio');
  const s = await startService(d, { HOMEPLUS_PREVIEW_ART: `http://127.0.0.1:${half.address().port}` });
  try {
    const items = (await s.call('GET', '/api/continue')).json.items;
    const pic = (i) => items.find((it) => it.id.endsWith(String(i))).background;
    const said = await get10(pic(0), s);
    assert.deepEqual([said.status, said.said, said.bytes < 2000], [200, 2000, true], 'its length is passed on, so what\'s missing shows');
    const unsaid = await get10(pic(1), s);
    assert.deepEqual([unsaid.said, unsaid.error], [null, 'ECONNRESET'], 'with no length to go by, the connection is reset');
    assert.equal((await get10(pic(2), s)).error, 'ECONNRESET');
    assert.equal((await get10(pic(2), s)).status, 502);
    assert.equal(big, 1, 'one too large isn\'t downloaded again');
    const images = path.join(d, 'config', 'images');
    assert.deepEqual(fs.existsSync(images) ? fs.readdirSync(images) : [], []);
  } finally {
    await s.stop();
    half.closeAllConnections();
    await new Promise((resolve) => half.close(resolve));
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('images: one the launcher hangs up on comes into the cache all the same; with no cache, its download stops', async () => {
  let endless = false; /* the endless picture's server was hung up on */
  const slow = http.createServer((req, res) => { /* /0: three bytes over 0.3 s, then done; /1: a byte every 50 ms for ever */
    res.writeHead(200, { 'Content-Type': 'image/jpeg' });
    let n = 0;
    const tick = setInterval(() => { res.write('x'); if (req.url === '/0' && ++n === 3) { clearInterval(tick); res.end(); } }, 100);
    res.on('close', () => { clearInterval(tick); if (req.url === '/1') endless = true; });
  });
  await new Promise((resolve) => slow.listen(0, '127.0.0.1', resolve));
  const hangUp = (s, p) => new Promise((resolve) => { /* the launcher asks for it, then drops it 0.1 s in */
    const req = http.get({ host: '127.0.0.1', port: s.port, path: p, headers: { 'X-Homeplus-Token': s.token } }, (res) => {
      res.on('data', () => {});
      setTimeout(() => { req.destroy(); resolve(); }, 100);
    });
    req.on('error', () => {});
  });
  const env = { HOMEPLUS_PREVIEW_ART: `http://127.0.0.1:${slow.address().port}`, HOMEPLUS_FETCH_TIMEOUT_MS: '2000', HOMEPLUS_FETCH_DEADLINE_MS: '20000' };
  const dirs = [], services = [];
  const start = async (cache) => {
    const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-images-hangup-'));
    dirs.push(d);
    fs.writeFileSync(path.join(d, 'apps.txt'), 'stremio|Stremio');
    if (!cache) { /* where the cache would go is a file: there's none */
      fs.mkdirSync(path.join(d, 'config'));
      fs.writeFileSync(path.join(d, 'config', 'images'), '');
    }
    const s = await startService(d, env);
    services.push(s);
    const items = (await s.call('GET', '/api/continue')).json.items;
    return { s, d, pic: (i) => items.find((it) => it.id.endsWith(String(i))).background };
  };
  try {
    const cached = await start(true);
    await hangUp(cached.s, cached.pic(0));
    await until(() => fs.existsSync(path.join(cached.d, 'config', 'images', cached.pic(0).slice('/img/'.length))), 3000, 'it to be kept');
    const uncached = await start(false);
    await hangUp(uncached.s, uncached.pic(1));
    await until(() => endless, 2000, 'its download to stop (its deadline: 20 s)');
  } finally {
    for (const s of services) await s.stop();
    slow.closeAllConnections();
    await new Promise((resolve) => slow.close(resolve));
    for (const d of dirs) fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('images: a redirect to the TV itself is refused', async () => {
  assert.equal((await get(pics[3])).status, 502);
  assert.equal(art.hits.some((h) => h.path === '/x'), false, 'and not followed');
});

/* another service, without the tests' exception for their own server on 127.0.0.1: the pictures'
 * server, written as base, is the TV itself, so its pictures are refused and never asked for */
async function refusedFromTheTV(base) {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-images-tv-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'stremio|Stremio');
  const s = await startService(d, { HOMEPLUS_PREVIEW_ART: base, HOMEPLUS_PREVIEW_ART_STRICT: '1' });
  try {
    const pic = (await s.call('GET', '/api/continue')).json.items.find((it) => it.id.endsWith('4')).background;
    const before = art.hits.length;
    const r = await new Promise((resolve) => {
      http.get({ host: '127.0.0.1', port: s.port, path: pic, headers: { 'X-Homeplus-Token': s.token } }, (res) => {
        res.resume();
        res.on('end', () => resolve(res.statusCode));
      }).on('error', () => resolve(0));
    });
    assert.equal(r, 404);
    assert.equal(art.hits.length, before, 'and not asked for');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
}

test('images: a picture from the TV itself is refused, not fetched', () => refusedFromTheTV(art.base));

/* Linux connects 0.0.0.0, and so [::ffff:0.0.0.0], to the machine itself, where the test's server listens */
test('images: also when its address is IPv4-mapped ([::ffff:0.0.0.0])', () =>
  refusedFromTheTV(`http://[::ffff:0.0.0.0]:${new URL(art.base).port}`));

test('images: remoteImages map is bounded with LRU eviction while keeping active keys valid', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-images-cap-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'stremio|Stremio');
  const imgSrv = await mockServer((req, url) => ({ body: `pic:${url.pathname}`, type: 'image/jpeg' }));
  const s = await startService(d, {
    HOMEPLUS_PREVIEW_ART: imgSrv.base,
    HOMEPLUS_REMOTE_IMAGES_MAX: '5'
  });
  try {
    // /api/continue registers 5 items x 3-4 URLs (>5 total keys); each item's background points at imgSrv.base
    const items = (await s.call('GET', '/api/continue')).json.items;
    assert.ok(items.length >= 5, `expected >=5 items, got ${items.length}`);
    const evicted = items[0].background;
    const recent = items[items.length - 1].background;
    assert.equal((await get(evicted, s)).status, 404, 'oldest item key evicted past cap');
    assert.equal((await get(recent, s)).status, 200, 'most recent item background stays valid');
  } finally {
    await s.stop();
    await imgSrv.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});
