/* TMDB's key, and Trakt's and YouTube's clients, pasted on a phone, and Emby's sign-in, typed on one: the launcher opens the keys page
 * and shows its link as a QR code; the page is on the local network, at a path no one can guess, until the keys are saved. The real
 * service, with a stand-in TMDB that takes any key but "bad", and a stand-in Emby server. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const { startService, mockServer, configStore, quiet, last, sleep, until } = require('./helpers');
const { URL, URLSearchParams } = require('url');
const { requestOptions } = require('../service/net');
const { rmSync } = require('../service/remove');
const qr = require('../service/qr');
const createKeysPage = require('../service/keys');
const createEmby = require('../service/emby');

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
  process.env.HOMEPLUS_KEYS_HOST = '127.0.0.1';
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-keys-page-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  tmdbServer = http.createServer((req, res) => {
    const u = new URL(req.url, 'http://x');
    res.writeHead(u.searchParams.get('api_key') === 'bad' ? 401 : 200, { 'Content-Type': 'application/json' });
    res.end('{}');
  });
  await new Promise((r) => tmdbServer.listen(0, '127.0.0.1', r));
  svc = await startService(dir, { HOMEPLUS_TMDB: `http://127.0.0.1:${tmdbServer.address().port}` });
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
  assert.deepEqual((await call('GET', '/api/keys')).json, { open: false, url: '', tmdb: false, trakt: false, youtube: false, jellyfin: false, emby: false });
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
  assert.deepEqual((await call('GET', '/api/keys')).json, { open: true, url, tmdb: false, trakt: false, youtube: false, jellyfin: false, emby: false });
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
  assert.deepEqual((await call('GET', '/api/keys')).json, { open: false, url: '', tmdb: true, trakt: true, youtube: true, jellyfin: true, emby: false });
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

/* A stand-in Emby server: Ann's, with a password that needs escaping, and a film of hers */
const PASSWORD = ' a+b&c="d"% ';
async function embyServer(t) {
  const emby = await mockServer((req, url, body) => {
    if (url.pathname === '/emby/Users/AuthenticateByName') {
      const sent = JSON.parse(body);
      return sent.Username === 'ann' && sent.Pw === PASSWORD ? { json: { AccessToken: 'the-token', User: { Id: 'u1', Name: 'Ann' } } } : { status: 401, body: 'no' };
    }
    if (url.pathname === '/emby/Users/u1/Items/Resume') {
      return { json: { Items: [{ Id: 'm1', Type: 'Movie', Name: 'Film', RunTimeTicks: 100, UserData: { PlaybackPositionTicks: 40 }, BackdropImageTags: ['b1'], ImageTags: {} }] } };
    }
    if (url.pathname === '/emby/Shows/NextUp') return { json: { Items: [] } };
    return { status: 204, body: '' };
  });
  t.after(() => emby.close());
  return emby;
}
const configFile = () => path.join(dir, 'config', 'config.json');
const config = () => JSON.parse(fs.readFileSync(configFile(), 'utf8'));

test('keys: opened for Emby, it signs in to a server instead, and the password goes nowhere else', async (t) => {
  const emby = await embyServer(t);
  fs.writeFileSync(configFile(), JSON.stringify(Object.assign(config(), { embyServer: emby.base }))); /* (signed in there before: none is looked for) */
  const { url, emby: connected } = (await call('POST', '/api/keys/open', { body: { for: 'emby' } })).json;
  assert.equal(connected, false);
  let r = await fetchPage(url);
  assert.ok(r.html.indexOf(`value="${emby.base}"`) > 0, 'the address to start from, to be changed');
  assert.match(r.html, /name="embyServer"[^>]* required/);
  assert.match(r.html, /name="embyUser"[^>]* required/);
  assert.match(r.html, /name="embyPassword" type="password"/);
  assert.doesNotMatch(r.html, /name="(tmdbKey|jellyfinServer)"/);

  r = await fetchPage(url, { embyServer: `${emby.base}/`, embyUser: 'a"nn', embyPassword: 'not-it' });
  assert.match(r.html, /class="err">Wrong user name or password</);
  assert.ok(r.html.indexOf(`value="${emby.base}/"`) > 0 && r.html.indexOf('value="a&quot;nn"') > 0, 'what was typed stays, to be corrected');
  assert.ok(r.html.indexOf('not-it') < 0, 'but the password isn\'t sent back');
  r = await fetchPage(url, {});
  assert.match(r.html, /valid server URL/);
  assert.equal((await call('GET', '/api/keys')).json.open, true, 'and the page stays open');

  const waiting = call('GET', '/api/events');
  r = await fetchPage(url, { embyServer: emby.base, embyUser: ' ann ', embyPassword: PASSWORD });
  assert.match(r.html, /class="ok">Emby connected</);
  assert.doesNotMatch(r.html, /<form/);
  assert.deepEqual(JSON.parse(last(emby.hits).body), { Username: 'ann', Pw: PASSWORD }, 'the password as it was typed');
  assert.deepEqual((await waiting).json, { events: ['keys'] });
  assert.equal((await call('GET', '/api/keys')).json.emby, true);
  assert.equal(config().emby.token, 'the-token');
  for (const file of [configFile(), path.join(dir, 'service.log')]) {
    const text = fs.readFileSync(file, 'utf8');
    assert.ok(text.indexOf('not-it') < 0 && text.indexOf('a+b&c=') < 0, `${file} has a password`);
  }
  await sleep(800);
  assert.equal((await call('GET', '/api/keys')).json.open, false);
  await assert.rejects(fetchPage(url), 'closed');
});

test('keys: signed in to Emby, its list comes through the service, until it\'s signed out', async (t) => {
  const emby = await embyServer(t);
  fs.writeFileSync(configFile(), JSON.stringify(Object.assign(config(), { emby: { url: emby.base, name: 'Emby', userId: 'u1', user: 'Ann', token: 'the-token' } })));
  const list = (await call('GET', '/api/continue?source=emby')).json;
  assert.deepEqual([list.source, list.connected], ['emby', true]);
  assert.deepEqual(list.items.map((it) => [it.id, it.name, it.progress]), [['m1', 'Film', 0.4]]);
  assert.ok(list.items.every((it) => it.background.indexOf('/img/') === 0), 'its pictures through the service: their addresses have the token');
  assert.equal((await call('POST', '/api/emby/link')).status, 404, 'Emby has no code to show on the TV');
  assert.equal((await call('POST', '/api/emby/disconnect')).json.connected, false);
  assert.deepEqual([last(emby.hits).method, last(emby.hits).path], ['POST', '/emby/Sessions/Logout']);
  assert.deepEqual((await call('GET', '/api/continue?source=emby')).json, { source: 'emby', connected: false, items: [] });
});

test('keys: opened again after Emby\'s sign-in, it\'s the keys\'', async () => {
  await call('POST', '/api/keys/open', { body: { for: 'emby' } });
  const { url } = (await call('POST', '/api/keys/open', { body: {} })).json;
  const { html } = await fetchPage(url);
  assert.match(html, /name="tmdbKey"/);
  assert.doesNotMatch(html, /name="embyPassword"/);
});

test('keys: opened again just after it was used, the page stays open', async (t) => {
  const emby = await embyServer(t);
  for (const [wanted, form] of [[{}, { traktClientId: 'an-id' }], [{ for: 'emby' }, { embyServer: emby.base, embyUser: 'ann', embyPassword: PASSWORD }]]) {
    const { url } = (await call('POST', '/api/keys/open', { body: wanted })).json;
    assert.match((await fetchPage(url, form)).html, /class="ok"/);
    const again = (await call('POST', '/api/keys/open')).json;
    await sleep(800); /* (once used, it closes after 500 ms) */
    const now = (await call('GET', '/api/keys')).json;
    assert.deepEqual([now.open, now.url], [true, again.url], form.embyUser ? 'Emby\'s' : 'the keys\'');
  }
});

test('keys: a slow answer to a page the TV has since closed, or opened for something else, leaves the new one alone', async (t) => {
  let answer; /* ends the wait */
  const slow = await mockServer(() => new Promise((resolve) => { answer = () => resolve({ json: { AccessToken: 'tok', User: { Id: 'u1', Name: 'Ann' } } }); }));
  t.after(() => slow.close());
  const store = configStore({ embyServer: slow.base }), told = [], none = { status: () => ({}) };
  const tmdb = { status: none.status, setKey: () => new Promise((resolve) => { answer = resolve; }) };
  const emby = createEmby(Object.assign({ log: quiet, version: 'test' }, store));
  const page = createKeysPage({ tmdb, trakt: none, youtube: none, jellyfin: none, emby, log: quiet, emit: (name) => told.push(name) });
  t.after(() => page.close());
  const sends = async (wanted, form) => { /* the phone, and what it's told */
    answer = null;
    const told = fetchPage((await page.open(wanted)).url, form).then((r) => r.status, () => 'hung up');
    await until(() => answer);
    return { told };
  };
  const signIn = ['emby', { embyServer: slow.base, embyUser: 'ann', embyPassword: PASSWORD }], key = [undefined, { tmdbKey: 'a-key' }];
  for (const [sent, next, closed] of [[signIn, 'emby', true], [signIn, undefined, false], [key, 'emby', true]]) {
    const phone = await sends(...sent);
    if (closed) page.close();
    const { url } = await page.open(next);
    answer();
    await sleep(800); /* (once used, a page closes after 500 ms) */
    assert.deepEqual([page.status().open, page.status().url], [true, url]);
    assert.equal(await phone.told, closed ? 'hung up' : 404);
    page.close();
  }
  assert.deepEqual(told, [], 'the launcher isn\'t told that the one on screen is done');
  assert.equal(store.get().emby, undefined, 'the sign-in isn\'t kept: the TV closed its page');

  await sends(...key);
  page.close();
  answer();
  await until(() => told.length, 2000, 'the launcher to be told');
  assert.deepEqual(told, ['keys'], 'a key is saved all the same: with no page on screen, the launcher hears of it');
});
