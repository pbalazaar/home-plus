/* TMDB's key, and Trakt's and YouTube's clients, pasted on a phone: the launcher opens the keys page and shows its link as a QR code;
 * the page is on the local network, at a path no one can guess, until the keys are saved. The real service, with a
 * stand-in TMDB that takes any key but "bad". */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const { startService } = require('./helpers');
const { URL, URLSearchParams } = require('url');
const { requestOptions } = require('../service/net');
const { rmSync } = require('../service/remove');
const qr = require('../service/qr');

let svc, dir, tmdbServer;
const call = (...args) => svc.call(...args);

/* the page, as a phone asks for it */
function fetchPage(url, form) {
  return new Promise((resolve, reject) => {
    const body = form ? new URLSearchParams(form).toString() : '';
    const req = http.request(requestOptions(url, { method: form ? 'POST' : 'GET', headers: form ? { 'Content-Type': 'application/x-www-form-urlencoded', 'Content-Length': Buffer.byteLength(body) } : {} }), (res) => {
      let buf = '';
      res.on('data', (c) => { buf += c; });
      res.on('end', () => resolve({ status: res.statusCode, html: buf }));
    });
    req.on('error', reject);
    req.end(body || undefined);
  });
}

test.before(async () => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-keys-page-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  tmdbServer = http.createServer((req, res) => {
    const u = new URL(req.url, 'http://x');
    res.writeHead(u.searchParams.get('api_key') === 'bad' ? 401 : 200, { 'Content-Type': 'application/json' });
    res.end('{}');
  });
  await new Promise((r) => tmdbServer.listen(0, '127.0.0.1', r));
  svc = await startService(dir, { HOMEPLUS_KEYS_HOST: '127.0.0.1', HOMEPLUS_TMDB: `http://127.0.0.1:${tmdbServer.address().port}` });
});

test.after(async () => {
  if (svc) await svc.stop();
  tmdbServer.close();
  rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('qr: a link becomes a QR code of the right size, as a PNG', () => {
  const link = 'http://192.168.1.23:40000/0123456789abcdef0123456789abcdef';
  const g = qr.encode(link);
  assert.equal(g.length, 33, 'version 4: up to 62 bytes at level M');
  assert.ok(g[0][0] && g[0][6] && !g[1][1] && g[2][2], 'a finder pattern in the corner');
  const png = qr.png(link, 4);
  assert.equal(png.readUInt32BE(0), 0x89504e47);
  assert.equal(png.readUInt32BE(16), (33 + 8) * 4, 'with its 4-module margin');
  assert.throws(() => qr.encode('x'.repeat(300)), /too long/);
});

test('keys: closed until the launcher opens it; then a link with 128 random bits, and its QR code', async () => {
  assert.deepEqual((await call('GET', '/api/keys')).json, { open: false, url: '', tmdb: false, trakt: false, youtube: false, jellyfin: false });
  assert.equal((await call('GET', '/api/keys/qr')).status, 404);
  assert.equal((await call('POST', '/api/keys/open', { auth: false })).status, 403, 'only the launcher opens it');
  const st = (await call('POST', '/api/keys/open')).json;
  assert.equal(st.open, true);
  assert.match(st.url, /^http:\/\/127\.0\.0\.1:\d+\/[0-9a-f]{32}$/);
  assert.equal((await call('POST', '/api/keys/open')).json.url, st.url, 'asked again, the same page');
  const port = new URL(st.url).port;
  assert.equal((await fetchPage(`http://127.0.0.1:${port}/`)).status, 404, 'not without the path');
  assert.equal((await fetchPage(`http://127.0.0.1:${port}/${'0'.repeat(32)}`)).status, 404);
  const page = await fetchPage(st.url);
  assert.equal(page.status, 200);
  assert.match(page.html, /name="tmdbKey"/);
  assert.match(page.html, /name="traktClientSecret"/);
  assert.match(page.html, /name="youtubeClientId"/);
  assert.match(page.html, /name="youtubeClientSecret"/);
  assert.match(page.html, /name="jellyfinServer"/);
});

test('keys: a key TMDB turns down, a Trakt Secret without an ID, an invalid YouTube client, or a bad Jellyfin URL isn\'t kept, and the page stays open', async () => {
  const { url } = (await call('GET', '/api/keys')).json;
  let r = await fetchPage(url, { tmdbKey: 'bad' });
  assert.match(r.html, /TMDB didn(&#39;|')t accept that key/);
  r = await fetchPage(url, { traktClientSecret: 'old-secret' });
  assert.match(r.html, /needs a Client ID/);
  r = await fetchPage(url, { youtubeClientId: 'AIzaSyAnApiKeyInstead', youtubeClientSecret: 'secret' });
  assert.match(r.html, /YouTube: That isn(&#39;|’)t a Google OAuth Client ID/);
  r = await fetchPage(url, { youtubeClientId: '123-abc.apps.googleusercontent.com' });
  assert.match(r.html, /YouTube needs the client(&#39;|’)s secret too/);
  r = await fetchPage(url, { jellyfinServer: '192.168.1.10:8096' });
  assert.match(r.html, /Jellyfin: The server URL must start with http:\/\/ or https:\/\//);
  r = await fetchPage(url, { jellyfinServer: 'http://' });
  assert.match(r.html, /Jellyfin: That doesn(&#39;|’)t look like a valid server URL/);
  r = await fetchPage(url, {});
  assert.match(r.html, /Nothing to save/);
  assert.deepEqual((await call('GET', '/api/keys')).json, { open: true, url, tmdb: false, trakt: false, youtube: false, jellyfin: false });
});

test('keys: saved, the launcher hears of it, and the link stops working', async () => {
  const { url } = (await call('GET', '/api/keys')).json;
  const waiting = call('GET', '/api/events');
  const r = await fetchPage(url, { tmdbKey: ' good-key ', traktClientId: 'id<script>',
    youtubeClientId: ' 123-abc.apps.googleusercontent.com ', youtubeClientSecret: ' GOCSPX-secret ',
    jellyfinServer: ' HTTP://192.168.1.10:8096/ ' });
  assert.match(r.html, /TMDB key saved/);
  assert.match(r.html, /Trakt saved/);
  assert.match(r.html, /YouTube saved/);
  assert.match(r.html, /Jellyfin server saved/);
  assert.ok(!r.html.toLowerCase().includes('<script'), 'what was pasted isn\'t put in the page');
  assert.deepEqual((await waiting).json, { events: ['keys'] });
  const cfg = JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8'));
  assert.equal(cfg.tmdbKey, 'good-key');
  assert.equal(cfg.traktClientId, 'id<script>');
  assert.equal(cfg.traktClientSecret, '');
  assert.equal(cfg.youtubeClientId, '123-abc.apps.googleusercontent.com');
  assert.equal(cfg.youtubeClientSecret, 'GOCSPX-secret');
  assert.equal(cfg.jellyfinServer, 'http://192.168.1.10:8096');
  await new Promise((res) => setTimeout(res, 800));
  assert.deepEqual((await call('GET', '/api/keys')).json, { open: false, url: '', tmdb: true, trakt: true, youtube: true, jellyfin: true });
  await assert.rejects(fetchPage(url), 'closed');
});

test('keys: older Trakt apps can still save a Client Secret', async () => {
  const { url } = (await call('POST', '/api/keys/open')).json;
  const r = await fetchPage(url, { traktClientId: 'old-id', traktClientSecret: 'old-secret' });
  assert.match(r.html, /Trakt saved/);
  const cfg = JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8'));
  assert.equal(cfg.traktClientId, 'old-id');
  assert.equal(cfg.traktClientSecret, 'old-secret');
});
