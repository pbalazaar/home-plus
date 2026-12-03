/* Stremio Origin, as Home+ uses it (service/stremio-origin.js): the link that opens a title, and the app closed first
 * when it runs; and its receiver, against a stand-in for it (tools/native-preview/stremio-origin.js, made from the
 * app's src/core/cast.c): pairing with the code it shows, the token kept, a title played from its place, and the one
 * connection kept while the app runs. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { configStore, sleep, until, freshRequire } = require('./helpers');
const { rmSync } = require('../service/remove');
const standIn = require('../tools/native-preview/stremio-origin');

const EPISODE = { id: 'tt0903747', type: 'series', name: 'Breaking Bad', videoId: 'tt0903747:2:5', season: 2, episode: 5, position: 1234.6,
  poster: 'https://images.metahub.space/poster/medium/tt0903747/img', background: 'https://images.metahub.space/background/large/tt0903747/img',
  logo: 'https://images.metahub.space/logo/medium/tt0903747/img' };
const MOVIE = { id: 'tt0133093', type: 'movie', name: 'The Matrix', videoId: 'tt0133093', season: 0, episode: 0, position: 600 };

/* the module, on a stand-in receiver (rx: its options; cfg: config.json) */
async function setup(rx = {}, cfg = {}, reachMs = 1500) {
  const receiver = await standIn(rx).listen();
  process.env.HOMEPLUS_STREMIO_ORIGIN = `127.0.0.1:${receiver.port}`;
  process.env.HOMEPLUS_STREMIO_ORIGIN_REACH_MS = String(reachMs);
  const store = configStore(cfg), lines = [];
  const so = freshRequire('../service/stremio-origin')({ log: (...a) => lines.push(a.join(' ')), readConfig: store.readConfig, writeConfig: store.writeConfig });
  return { receiver, store, so, lines };
}
const sent = (rx, t) => rx.got.filter((m) => m.t === t);

test('stremio origin: the code the app shows pairs Home+, and the token is kept', async () => {
  const { receiver, store, so } = await setup();
  try {
    assert.deepEqual(so.status(), { paired: false, pairing: false, asking: false });
    assert.deepEqual(await so.pair(), {});
    assert.deepEqual(sent(receiver, 'pair'), [{ t: 'pair' }], 'it asks for a code');
    assert.equal(so.status().pairing, true, 'a code is up');
    assert.deepEqual(await so.code(receiver.CODE), { paired: true });
    assert.equal(store.get().stremioOriginToken, receiver.tokens[0], 'the app\'s token, in config.json');
    assert.deepEqual(so.status(), { paired: true, pairing: false, asking: false });
    await until(() => receiver.phones === 1, 2000, 'hello');
    assert.deepEqual(sent(receiver, 'hello'), [{ t: 'hello', token: receiver.tokens[0] }], 'and says hello on that connection');
  } finally {
    await receiver.close();
  }
});

test('stremio origin: a wrong code can be typed again; three lock pairing, and the code is gone', async () => {
  const { receiver, so } = await setup();
  try {
    await so.pair();
    assert.deepEqual(await so.code('0000'), { error: 'wrong' });
    assert.equal(so.status().pairing, true, 'still asking');
    assert.deepEqual(await so.code('1111'), { error: 'wrong' });
    assert.deepEqual(await so.code('2222'), { error: 'locked' });
    assert.equal(so.status().pairing, false);
    assert.deepEqual(await so.code(receiver.CODE), { error: 'expired' }, 'no code is up any more');
    assert.deepEqual(await so.pair(), { error: 'locked' }, 'and it won\'t show one for a minute');
  } finally {
    await receiver.close();
  }
});

test('stremio origin: a title plays from its place, or from its start, on the one connection', async () => {
  const { receiver, so } = await setup({ tokens: ['a'.repeat(32)] }, { stremioOriginToken: 'a'.repeat(32) });
  try {
    assert.deepEqual(await so.play(EPISODE, false), { played: true });
    assert.deepEqual(sent(receiver, 'playbest'), [{ t: 'playbest', title: 'Breaking Bad', pos: 1234,
      meta: { type: 'series', id: 'tt0903747', vid: 'tt0903747:2:5', poster: EPISODE.poster, background: EPISODE.background, logo: EPISODE.logo, season: 2, episode: 5 } }]);
    assert.deepEqual(await so.play(MOVIE, true), { played: true });
    assert.equal(sent(receiver, 'playbest')[1].pos, 0, 'from the start');
    assert.equal(sent(receiver, 'playbest')[1].meta.vid, 'tt0133093');
    assert.equal(sent(receiver, 'hello').length, 1, 'one hello: its "Phone connected" once a run');
    assert.equal(receiver.phones, 1);
  } finally {
    await receiver.close();
  }
});

test('stremio origin: an app still starting is waited for; one that never answers is given up on', async () => {
  const rx = standIn({ tokens: ['b'.repeat(32)] });
  await rx.listen();
  const port = rx.port;
  await rx.close(); /* (its port, closed: the app isn't running yet) */
  process.env.HOMEPLUS_STREMIO_ORIGIN = `127.0.0.1:${port}`;
  process.env.HOMEPLUS_STREMIO_ORIGIN_REACH_MS = '3000';
  const store = configStore({ stremioOriginToken: 'b'.repeat(32) });
  const so = freshRequire('../service/stremio-origin')({ log: () => {}, readConfig: store.readConfig, writeConfig: store.writeConfig });
  try {
    setTimeout(() => rx.listen(port), 1200);
    const t0 = Date.now();
    assert.deepEqual(await so.play(MOVIE, false), { played: true });
    assert.ok(Date.now() - t0 >= 1000, 'it waited for the app');
    await rx.close();
    let wanted = true;
    setTimeout(() => { wanted = false; }, 600);
    const t1 = Date.now();
    assert.deepEqual(await so.play(MOVIE, false, () => wanted), { played: false });
    assert.ok(Date.now() - t1 < 2000, 'and stops trying once it isn\'t wanted');
  } finally {
    await rx.close();
  }
});

test('stremio origin: a token the app no longer knows is forgotten', async () => {
  const { receiver, store, so } = await setup({ tokens: [] }, { stremioOriginToken: 'c'.repeat(32) });
  try {
    assert.deepEqual(await so.play(MOVIE, false), { played: false, unpaired: true });
    assert.equal(store.get().stremioOriginToken, undefined);
    assert.equal(so.status().paired, false);
    assert.deepEqual(await so.play(MOVIE, false), { played: false, unpaired: true }, 'unpaired: not even tried');
    assert.equal(sent(receiver, 'hello').length, 1);
  } finally {
    await receiver.close();
  }
});

test('stremio origin: its pings are answered, and a closed app is connected to again', async () => {
  const { receiver, so } = await setup({ tokens: ['d'.repeat(32)], pingMs: 100 }, { stremioOriginToken: 'd'.repeat(32) });
  try {
    await so.play(MOVIE, false);
    await until(() => receiver.pongs >= 2, 2000, 'pongs');
    const port = receiver.port;
    await receiver.close(); /* the app closes */
    await sleep(100);
    await receiver.listen(port); /* and opens again */
    assert.deepEqual(await so.play(EPISODE, false), { played: true });
    assert.equal(sent(receiver, 'hello').length, 2, 'a hello on the new connection');
  } finally {
    await receiver.close();
  }
});

test('stremio origin: a pairing given up takes the code off the app\'s screen', async () => {
  const { receiver, so } = await setup();
  try {
    await so.pair();
    assert.ok(receiver.pairing, 'the code is up');
    so.cancel();
    await until(() => !receiver.pairing, 2000, 'the code to go');
    assert.deepEqual(await so.code(receiver.CODE), { error: 'expired' });
    so.forget('a test');
    assert.equal(so.status().paired, false);
  } finally {
    await receiver.close();
  }
});

test('stremio origin: a pairing given up while the app is still starting asks it for nothing', async () => {
  const rx = standIn();
  await rx.listen();
  const port = rx.port;
  await rx.close(); /* (not running yet) */
  process.env.HOMEPLUS_STREMIO_ORIGIN = `127.0.0.1:${port}`;
  process.env.HOMEPLUS_STREMIO_ORIGIN_REACH_MS = '3000';
  const store = configStore({});
  const so = freshRequire('../service/stremio-origin')({ log: () => {}, readConfig: store.readConfig, writeConfig: store.writeConfig });
  try {
    const asked = so.pair();
    await sleep(200);
    assert.equal(so.status().asking, true);
    so.cancel();
    assert.equal(so.status().asking, false);
    await rx.listen(port);
    assert.deepEqual(await asked, { error: 'cancelled' });
    await sleep(300);
    assert.deepEqual(rx.got, [], 'no code on its screen');
  } finally {
    await rx.close();
  }
});

test('stremio origin: no app at all: pairing says so', async () => {
  const { receiver, so } = await setup({}, {}, 600);
  await receiver.close();
  assert.deepEqual(await so.pair(), { error: 'unreachable' });
  assert.equal(so.status().asking, false);
});

/* the module with only a log, and luna: what the app manager answers */
const bare = (luna, lines = []) => freshRequire('../service/stremio-origin')({ log: (...a) => lines.push(a.join(' ')),
  readConfig: () => ({}), writeConfig: () => {}, luna });

/* a stand-in app manager: the apps it runs, and one closed stops quitMs later (null: never); its calls, in order */
function appManager(running, quitMs) {
  const calls = [];
  const luna = async (uri, params) => {
    const method = uri.slice(uri.lastIndexOf('/') + 1);
    calls.push({ method, params, t: Date.now() });
    if (method === 'running') return { returnValue: true, running: running.map((id) => ({ id })) };
    if (method !== 'closeByAppId') return { returnValue: false, errorText: 'not here' };
    if (quitMs !== null) setTimeout(() => { if (running.indexOf(params.id) >= 0) running.splice(running.indexOf(params.id), 1); }, quitMs);
    return { returnValue: true };
  };
  return { luna, calls, methods: () => calls.map((c) => c.method) };
}

test('stremio origin: the link that opens a title, as the app reads it', () => {
  const so = bare(null);
  assert.equal(so.link(EPISODE), 'stremio:///detail/series/tt0903747/tt0903747:2:5');
  assert.equal(so.link(MOVIE), 'stremio:///detail/movie/tt0133093', 'a film is its own video: none in its link');
  assert.equal(so.link({ id: 'tt0903747', type: 'series', videoId: 'tt0903747' }), 'stremio:///detail/series/tt0903747', 'a series, no episode yet');
  assert.equal(so.link({ id: 'kitsu:42189', type: 'series', videoId: 'kitsu:42189:1' }), 'stremio:///detail/series/kitsu:42189/kitsu:42189:1',
    'the ids as Stremio has them: the app reads no escapes');
  assert.equal(so.link({ id: 'tt0133093' }), 'stremio:///detail/movie/tt0133093', 'no type: a film');
  assert.equal(so.link({ id: 'a/b', type: 'movie', videoId: 'a/b' }), null, 'a "/" would split it');
  assert.equal(so.link({ id: 'tt1', type: 'series', videoId: 'tt1:1/2' }), null);
  assert.equal(so.link({ id: '', type: 'movie' }), null, 'no id');
  const id = (n) => 'x'.repeat(n);
  assert.equal(so.link({ id: id(375), type: 'movie' }).length, 399, 'the longest the app keeps');
  assert.equal(so.link({ id: id(376), type: 'movie' }), null, 'longer, it would be cut');
});

test('stremio origin: an app from 1.2 on takes a link; an older one doesn\'t; one webOS gives no version for, as if it did', async () => {
  const versioned = (version) => bare(async (uri, params) => (uri.endsWith('/getAppInfo') && params.id === 'tv.stremioorigin.app'
    ? { returnValue: true, appInfo: { id: params.id, version } } : { returnValue: false }));
  for (const [version, takes] of [['1.2.0', true], ['1.2.1', true], ['1.10.0', true], ['2.0.0', true], ['1.1.1', false], ['0.9.0', false], ['', true]])
    assert.equal(await versioned(version).takesLinks(), takes, version || 'no version');
  assert.equal(await bare(async () => ({ returnValue: false, errorText: 'no such app' })).takesLinks(), true);
});

test('stremio origin: the version in the app\'s own appinfo.json counts, not the one webOS read at its install', async () => {
  const folder = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-stremio-origin-'));
  const installed = (version, folderPath) => bare(async (uri, params) => (uri.endsWith('/getAppInfo') && params.id === 'tv.stremioorigin.app'
    ? { returnValue: true, appInfo: { id: params.id, version, folderPath } } : { returnValue: false }));
  const onDisk = (text) => fs.writeFileSync(path.join(folder, 'appinfo.json'), text);
  try {
    onDisk(JSON.stringify({ id: 'tv.stremioorigin.app', version: '1.2.1' }));
    assert.equal(await installed('1.1.1', folder).takesLinks(), true, 'updated in place: webOS still says 1.1.1');
    onDisk(JSON.stringify({ id: 'tv.stremioorigin.app', version: '1.1.1' }));
    assert.equal(await installed('1.2.0', folder).takesLinks(), false, 'and back');
    onDisk(JSON.stringify({ id: 'tv.stremioorigin.app' }));
    assert.equal(await installed('1.1.1', folder).takesLinks(), false, 'no version in it: what webOS says');
    onDisk('{ not json');
    assert.equal(await installed('1.1.1', folder).takesLinks(), false, 'unreadable: what webOS says');
    assert.equal(await installed('1.2.0', path.join(folder, 'gone')).takesLinks(), true, 'no such folder: what webOS says');
  } finally {
    rmSync(folder, { recursive: true, force: true });
  }
});

test('stremio origin: before a link, the app is closed if it runs, and waited for till it has stopped', async () => {
  const idle = appManager(['netflix'], 0);
  assert.equal(await bare(idle.luna).closed(), true);
  assert.deepEqual(idle.methods(), ['running'], 'not running: nothing closed');
  assert.equal(await bare(async () => ({ returnValue: false })).closed(), true, 'no answer: as if not running');

  const am = appManager(['tv.stremioorigin.app', 'netflix'], 300), lines = [];
  const start = Date.now();
  assert.equal(await bare(am.luna, lines).closed(), true);
  assert.ok(Date.now() - start >= 300, 'once it had stopped');
  assert.deepEqual(am.calls.filter((c) => c.method === 'closeByAppId').map((c) => c.params), [{ id: 'tv.stremioorigin.app' }], 'only it');
  assert.equal(am.methods()[am.calls.length - 1], 'running', 'asked till it had stopped');
  assert.match(lines.join('\n'), /closing it/);
});

test('stremio origin: one that won\'t quit is launched after a while all the same; another OK meanwhile stops the wait', async () => {
  process.env.HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS = '400';
  try {
    const stuck = appManager(['tv.stremioorigin.app'], null), lines = [];
    const start = Date.now();
    assert.equal(await bare(stuck.luna, lines).closed(), true, 'to be launched');
    assert.ok(Date.now() - start >= 400);
    assert.match(lines.join('\n'), /still running 400 ms after it was closed/);

    const other = appManager(['tv.stremioorigin.app'], null);
    let wanted = true;
    setTimeout(() => { wanted = false; }, 100);
    assert.equal(await bare(other.luna).closed(() => wanted), false, 'nothing to launch');
    const asked = other.calls.length;
    await sleep(300);
    assert.equal(other.calls.length, asked, 'and nothing more asked');
  } finally {
    delete process.env.HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS;
  }
});
