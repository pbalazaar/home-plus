'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const { mockServer, configStore, quiet, sleep, until, freshRequire } = require('./helpers');
const { gate, quickPolls, clock } = require('./held');

const EPISODE = { ratingKey: '101', type: 'episode', title: 'North Wind', grandparentTitle: 'Glass City', parentIndex: 3, index: 2,
  viewOffset: 15 * 60000, duration: 45 * 60000, thumb: '/library/metadata/101/thumb', grandparentArt: '/library/metadata/100/art',
  lastViewedAt: 1760990000, Image: [{ type: 'clearLogo', url: '/library/metadata/100/clearLogo/1' }] };
const MOVIE = { ratingKey: '202', type: 'movie', title: 'Paper Planes', viewOffset: 30 * 60000, duration: 120 * 60000,
  thumb: '/library/metadata/202/thumb', art: '/library/metadata/202/art' };
const NO_ART = { ratingKey: '303', type: 'episode', title: 'Calm', grandparentTitle: 'Still Water', parentIndex: 1, index: 1,
  viewOffset: 5 * 60000, duration: 30 * 60000, thumb: '/library/metadata/303/thumb' };

/* plex.tv, clients.plex.tv and two Plex servers ("Mine" under /mine, a friend's under /friend), all here */
let server, mode, deadUrl;
test.before(async () => {
  const dead = await mockServer(() => null);
  deadUrl = dead.base;
  await dead.close(); /* nothing answers there: an address that doesn't work from this TV */
  server = await mockServer(async (req, url) => {
    const p = url.pathname;
    if (mode.held) await mode.held.at(p); /* (held.js: its answer waits there) */
    if (p === '/api/v2/pins' && req.method === 'POST') return { status: 201, json: { id: 42, code: 'ABCD', qr: `${server.base}/qr.png`, expiresIn: 900 } };
    if (p === '/api/v2/pins/42') return { json: { authToken: mode.approved ? 'acct' : null } };
    if (p === '/api/v2/resources') {
      return { json: [
        { name: 'Friend', provides: 'server', owned: false, accessToken: 'f', connections: [{ uri: `${server.base}/friend`, local: true }] },
        { name: 'Mine', provides: 'server,player', owned: true, accessToken: 'srv',
          connections: [{ uri: deadUrl, local: true }, { uri: `${server.base}/mine`, local: false }] }] };
    }
    if (p === '/api/v2/user') return { json: { username: 'ann' } };
    if (p === '/mine/identity' || p === '/friend/identity') return { json: { MediaContainer: {} } };
    if (mode.down) return { status: 500, json: {} };
    if (mode.expired || req.headers['x-plex-token'] !== 'srv') return { status: 401, json: {} };
    if (p === '/mine/hubs/continueWatching') return mode.oldServer ? { status: 404, json: {} } : { json: { MediaContainer: { Hub: [{ Metadata: mode.noArt ? [NO_ART] : [EPISODE, MOVIE] }] } } };
    if (p === '/mine/library/onDeck') return { json: { MediaContainer: { Metadata: [EPISODE] } } };
    return null;
  });
  process.env.HOMEPLUS_PLEX_TV = server.base;
  process.env.HOMEPLUS_PLEX_CLIENTS = server.base;
});
test.after(() => server.close());
test.beforeEach(() => { mode = {}; });

const signedIn = () => ({ plexClient: 'client1', plex: { token: 'acct', user: 'ann', url: `${server.base}/mine`, server: 'Mine', serverToken: 'srv' } });
function makePlex(cfg) {
  const store = configStore(cfg);
  const createPlex = freshRequire('../service/plex');
  return { plex: createPlex({ ...store, log: quiet, version: 'test' }), store };
}

test('plex: the server\'s Continue Watching, pictures through its transcoder, and the clear logo', async () => {
  const { plex } = makePlex(signedIn());
  const [ep, movie] = await plex.items();
  const base = `${server.base}/mine`;
  assert.equal(ep.type, 'series');
  assert.equal(ep.name, 'Glass City');
  assert.equal(ep.season, 3);
  assert.equal(ep.episode, 2);
  assert.ok(Math.abs(ep.progress - 1 / 3) < 1e-9);
  assert.equal(ep.remainingMin, 30);
  assert.equal(ep.background, `${base}/photo/:/transcode?width=1920&height=1080&minSize=1&upscale=1&url=${encodeURIComponent(EPISODE.grandparentArt)}&X-Plex-Token=srv`);
  assert.equal(ep.logo, `${base}/library/metadata/100/clearLogo/1?X-Plex-Token=srv`);
  assert.equal(ep.lastWatched, new Date(1760990000 * 1000).toISOString());
  assert.equal(movie.type, 'movie');
  assert.equal(movie.remainingMin, 90);
  assert.equal(movie.logo, '');
});

test('plex: items without backdrop art still request a 1080p hero image from their thumb', async () => {
  mode.noArt = true;
  const { plex } = makePlex(signedIn());
  const [ep] = await plex.items();
  assert.equal(ep.background, `${server.base}/mine/photo/:/transcode?width=1920&height=1080&minSize=1&upscale=1&url=${encodeURIComponent(NO_ART.thumb)}&X-Plex-Token=srv`);
});

test('plex: older servers use On Deck', async () => {
  mode.oldServer = true;
  const { plex } = makePlex(signedIn());
  assert.deepEqual((await plex.items()).map((it) => it.id), ['101']);
});

test('plex: a rejected token signs out', async () => {
  mode.expired = true;
  const { plex, store } = makePlex(signedIn());
  assert.deepEqual(await plex.items(), []);
  assert.equal(store.get().plex, undefined);
});

test('plex: a failed refresh keeps the last list', async (t) => {
  const { plex } = makePlex(signedIn());
  const first = await plex.items();
  const now = Date.now();
  t.mock.method(Date, 'now', () => now + 61 * 1000);
  mode.down = true;
  assert.deepEqual(await plex.items(), first);
});

test('plex: sign-in with a PIN picks your own server, at the first address that answers', async () => {
  const { plex, store } = makePlex({ plexClient: 'client1' });
  const st = await plex.startLink();
  assert.deepEqual(st.pending, { code: 'ABCD', url: 'plex.tv/link', qr: `${server.base}/qr.png` });
  mode.approved = true;
  await until(() => plex.status().connected, 10000, 'the sign-in');
  assert.deepEqual(store.get().plex, { token: 'acct', user: 'ann', url: `${server.base}/mine`, server: 'Mine', serverToken: 'srv' });
});

test('plex: server discovery rejects loopback URIs to prevent SSRF and token leaks', async () => {
  process.env.HOMEPLUS_PLEX_STRICT = '1';
  const beforeHits = server.hits.filter((h) => h.path.endsWith('/identity')).length;
  try {
    const { plex, store } = makePlex({ plexClient: 'client1' });
    await plex.startLink();
    mode.approved = true;
    await until(() => !plex.status().pending && plex.status().error, 10000, 'discovery finished with no valid non-loopback server');
    assert.equal(store.get().plex, undefined, 'loopback server was not connected');
    const afterHits = server.hits.filter((h) => h.path.endsWith('/identity')).length;
    assert.equal(afterHits, beforeHits, 'loopback /identity was never probed with X-Plex-Token');
  } finally {
    delete process.env.HOMEPLUS_PLEX_STRICT;
  }
});

/* A sign-in that was signed out of while Plex was still answering stays signed out: once on each thing it's asked
 * (was the code approved? which servers? who is it?). */
for (const [asked, path] of [['whether the code was approved', '/api/v2/pins/42'], ['for its servers', '/api/v2/resources'], ['whose account it is', '/api/v2/user']]) {
  test(`plex: signed out while Plex is asked ${asked}, it stays signed out`, async (t) => {
    quickPolls(t);
    mode.approved = true;
    mode.held = gate(path);
    const { plex, store } = makePlex({ plexClient: 'client1' });
    assert.equal((await plex.startLink()).pending.code, 'ABCD');
    await mode.held.reached;
    assert.equal(plex.disconnect().pending, null, 'the code is gone');
    const from = server.hits.length;
    mode.held.open();
    /* (given its servers, Home+ tries their addresses before it looks at the sign-in again, and one that doesn't
     * answer takes a second or two to say so on Windows: wait for the one that does) */
    if (path === '/api/v2/resources') await until(() => server.hits.slice(from).some((h) => h.path === '/mine/identity'), 8000, 'the server that answers');
    await sleep(200);
    assert.equal(plex.status().connected, false);
    assert.equal(store.get().plex, undefined, 'nothing of it was kept');
    const hits = server.hits.length;
    await sleep(100);
    assert.equal(server.hits.length, hits, 'and the code isn\'t asked about again');
  });
}

test('plex: the code stays on show while the sign-in is finished, then it\'s connected', async (t) => {
  quickPolls(t);
  mode.approved = true;
  mode.held = gate('/api/v2/resources');
  const { plex } = makePlex({ plexClient: 'client1' });
  await plex.startLink();
  await mode.held.reached; /* approved, and Plex is being asked for the servers */
  const st = plex.status();
  assert.equal(st.connected, false);
  assert.equal(st.pending && st.pending.code, 'ABCD', 'not yet connected, and not without a code either: the launcher reads that as "the code expired"');
  mode.held.open();
  await until(() => plex.status().connected, 8000, 'the sign-in'); /* (a dead address takes a second or two on Windows) */
  assert.equal(plex.status().pending, null);
});

test('plex: a code approved in its last seconds still signs in, though it runs out meanwhile', async (t) => {
  quickPolls(t);
  const time = clock(t);
  mode.approved = true;
  mode.held = gate('/api/v2/resources');
  const { plex } = makePlex({ plexClient: 'client1' });
  await plex.startLink();
  await mode.held.reached; /* approved, and Plex is being asked for the servers */
  time.ahead(16 * 60 * 1000); /* ...which takes until after the code's 15 minutes */
  assert.equal(plex.status().pending.code, 'ABCD', 'a look meanwhile (the launcher\'s, every 3 s) doesn\'t end it');
  mode.held.open();
  await until(() => plex.status().connected, 8000, 'the sign-in');
});

test('plex: a list that arrives after signing out isn\'t kept, nor shown', async () => {
  const { plex } = makePlex(signedIn());
  mode.held = gate('/mine/hubs/continueWatching');
  const list = plex.items();
  await mode.held.reached; /* the server is still answering */
  plex.disconnect();
  mode.held.open();
  assert.deepEqual(await list, []);
  assert.deepEqual(await plex.items(), [], 'signed out: nothing of that account\'s is shown');
});

test('plex: a token refused after signing in again doesn\'t sign the new sign-in out', async () => {
  const { plex, store } = makePlex(signedIn());
  mode.held = gate('/mine/hubs/continueWatching');
  mode.expired = true; /* (the server will say the token is no good) */
  const list = plex.items();
  await mode.held.reached;
  const again = Object.assign({}, signedIn().plex, { serverToken: 'srv2', user: 'bea' });
  store.writeConfig(Object.assign({}, store.get(), { plex: again })); /* signed in again meanwhile, as another */
  mode.held.open();
  assert.deepEqual(await list, []);
  assert.deepEqual(store.get().plex, again, 'the answer was about the sign-in before');
});
