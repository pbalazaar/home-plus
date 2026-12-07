/* OK on a Stremio card with Stremio Origin, end to end: the real service on the preview's stand-in webOS, its Continue
 * Watching the preview's Stremio library, and a stand-in for Stremio Origin's receiver (tools/native-preview/
 * stremio-origin.js). OK opens the title by the app's link (one already running closed first, as it reads a link only
 * as it starts); Play From Beginning has the receiver play it, paired. What opens, what it's asked to play, what the
 * toasts say, and pairing as the launcher does it. Each test has a service and a receiver of its own, so they run at once. */
'use strict';

const { describe, test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, sleep, until } = require('./helpers');
const standIn = require('../tools/native-preview/stremio-origin');

const ORIGIN = 'tv.stremioorigin.app';
const TOKEN = 'e'.repeat(32);
const HINT = 'Note the code at the top of the screen, then press Home and type it in Home+';

/* the service, with Stremio Origin installed and its receiver up (rx: the receiver's options; paired: Home+ has a
 * token, the receiver's unless rx says otherwise) */
async function start({ rx = { tokens: [TOKEN] }, paired = true, env = {} } = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-origin-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), `${ORIGIN}|Stremio Origin,stremio|Stremio,youtube|YouTube`);
  const receiver = await standIn(rx).listen();
  const luna = path.join(dir, 'luna.log');
  const svc = await startService(dir, Object.assign({
    HOMEPLUS_PREVIEW_LUNA_LOG: luna,
    HOMEPLUS_PREVIEW_FOREGROUND: 'com.github.pbalazaar.homeplus', /* Home+ is in front */
    HOMEPLUS_STREMIO_ORIGIN: `127.0.0.1:${receiver.port}`
  }, env));
  const file = path.join(dir, 'config', 'config.json');
  const config = () => JSON.parse(fs.readFileSync(file, 'utf8'));
  if (paired) fs.writeFileSync(file, JSON.stringify(Object.assign(config(), { stremioOriginToken: TOKEN })));
  const lines = () => (fs.existsSync(luna) ? fs.readFileSync(luna, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l)) : []);
  return {
    receiver, config,
    post: (p, body = {}) => svc.call('POST', p, { body }),
    get: (p) => svc.call('GET', p),
    resume: (body) => svc.call('POST', '/api/resume', { body: Object.assign({ app: ORIGIN, source: 'stremio' }, body) }),
    calls: (method) => lines().filter((l) => l.uri === `luna://com.webos.applicationManager/${method}`), /* { params, t } */
    launches: () => lines().filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params),
    toasts: () => lines().filter((l) => l.uri.endsWith('/createToast')).map((l) => l.params.message),
    played: () => receiver.got.filter((m) => m.t === 'playbest'),
    async stop() {
      await svc.stop();
      await receiver.close();
      fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
    }
  };
}

async function withService(opts, run) {
  const t = await start(opts);
  try {
    await run(t);
  } finally {
    await t.stop();
  }
}

describe('OK on a Stremio card, with Stremio Origin', { concurrency: true }, () => {
  const EPISODE = 'stremio:///detail/series/tt0000000/tt0000000:1:3';

  test('unpaired: the app opens the episode by its link, and "Resuming"; its receiver isn\'t asked', () => withService({ paired: false }, async (t) => {
    const r = await t.resume({ id: 'tt0000000' });
    assert.equal(r.status, 200);
    assert.equal(r.json.returnValue, true);
    assert.deepEqual(t.launches(), [{ id: ORIGIN, params: { contentTarget: EPISODE } }]);
    assert.deepEqual(t.calls('closeByAppId'), [], 'it wasn\'t running: nothing to close');
    await until(() => t.toasts().length, 5000, 'the toast');
    assert.deepEqual(t.toasts(), ['Resuming “Severed Signals”']);
    await sleep(300);
    assert.deepEqual(t.receiver.got, []);
  }));

  test('paired, a film: its link too, with no video (a film is its own)', () => withService({}, async (t) => {
    assert.equal((await t.resume({ id: 'tt0000001' })).status, 200);
    assert.deepEqual(t.launches(), [{ id: ORIGIN, params: { contentTarget: 'stremio:///detail/movie/tt0000001' } }]);
    await until(() => t.toasts().length, 5000, 'the toast');
    assert.deepEqual(t.toasts(), ['Resuming “The Long Orbit”']);
    await sleep(300);
    assert.deepEqual(t.receiver.got, [], 'paired or not, OK goes by the link');
  }));

  test('running: it\'s closed first (it reads a link only as it starts), and opened with the link once it has stopped', () => withService({
    env: { HOMEPLUS_PREVIEW_RUNNING: `${ORIGIN},netflix`, HOMEPLUS_PREVIEW_QUIT_MS: '500' }
  }, async (t) => {
    assert.deepEqual((await t.resume({ id: 'tt0000002' })).json, { returnValue: true }); /* (and not superseded) */
    const close = t.calls('closeByAppId'), launch = t.calls('launch');
    assert.deepEqual(close.map((l) => l.params), [{ id: ORIGIN }], 'only Stremio Origin');
    assert.deepEqual(launch.map((l) => l.params), [{ id: ORIGIN, params: { contentTarget: 'stremio:///detail/series/tt0000002/tt0000002:3:5' } }]);
    assert.ok(launch[0].t - close[0].t >= 450, `launched ${launch[0].t - close[0].t} ms after the close: once it had stopped`);
  }));

  test('one that won\'t quit: opened with the link all the same, after the wait', () => withService({
    env: { HOMEPLUS_PREVIEW_RUNNING: ORIGIN, HOMEPLUS_PREVIEW_QUIT_MS: 'never', HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS: '600' }
  }, async (t) => {
    assert.deepEqual((await t.resume({ id: 'tt0000000' })).json, { returnValue: true }); /* (and not superseded) */
    const close = t.calls('closeByAppId'), launch = t.calls('launch');
    assert.equal(close.length, 1);
    assert.deepEqual(launch.map((l) => l.params), [{ id: ORIGIN, params: { contentTarget: EPISODE } }]);
    assert.ok(launch[0].t - close[0].t >= 550, `launched ${launch[0].t - close[0].t} ms after the close`);
  }));

  test('another OK while it closes: only the last title opens', () => withService({
    env: { HOMEPLUS_PREVIEW_RUNNING: ORIGIN, HOMEPLUS_PREVIEW_QUIT_MS: '1500' }
  }, async (t) => {
    const first = t.resume({ id: 'tt0000000' });
    await until(() => t.calls('closeByAppId').length, 5000, 'the close');
    const second = await t.resume({ id: 'tt0000001' });
    assert.deepEqual((await first).json, { returnValue: true, superseded: true });
    assert.equal(second.json.returnValue, true);
    assert.deepEqual(t.launches(), [{ id: ORIGIN, params: { contentTarget: 'stremio:///detail/movie/tt0000001' } }]);
    await until(() => t.toasts().length, 5000, 'the toast');
    await sleep(300);
    assert.deepEqual(t.toasts(), ['Resuming “The Long Orbit”']);
  }));

  test('another app in front while it closes: nothing opens over it', () => withService({
    env: { HOMEPLUS_PREVIEW_RUNNING: ORIGIN, HOMEPLUS_PREVIEW_QUIT_MS: '1500', HOMEPLUS_PREVIEW_LAUNCH_FRONT: '1' }
  }, async (t) => {
    const ok = t.resume({ id: 'tt0000000' });
    await until(() => t.calls('closeByAppId').length, 5000, 'the close');
    assert.equal((await t.post('/api/launch', { id: 'netflix' })).status, 200);
    assert.deepEqual((await ok).json, { returnValue: true, superseded: true });
    assert.deepEqual(t.launches(), [{ id: 'netflix' }]);
  }));

  test('a Stremio Origin before 1.2 (no link), paired: its receiver plays the title from its place, as before', () => withService({
    env: { HOMEPLUS_PREVIEW_APP_VERSIONS: JSON.stringify({ [ORIGIN]: '1.1.1' }) }
  }, async (t) => {
    assert.equal((await t.resume({ id: 'tt0000000' })).json.returnValue, true);
    assert.deepEqual(t.launches(), [{ id: ORIGIN, params: { cast: 1 } }]);
    await until(() => t.played().length, 5000, 'playbest');
    assert.equal(t.played()[0].pos, 1200, 'from its place, in seconds');
    await until(() => t.toasts().length, 5000, 'the toast');
    assert.deepEqual(t.toasts(), ['Resuming “Severed Signals”']);
  }));

  test('a Stremio Origin before 1.2, unpaired: it opens, and the toast says where the title is', () => withService({
    paired: false, env: { HOMEPLUS_PREVIEW_APP_VERSIONS: JSON.stringify({ [ORIGIN]: '1.1.1' }) }
  }, async (t) => {
    assert.equal((await t.resume({ id: 'tt0000000' })).json.returnValue, true);
    assert.deepEqual(t.launches(), [{ id: ORIGIN }]);
    await until(() => t.toasts().length, 5000, 'the toast');
    await sleep(300);
    assert.deepEqual(t.toasts(), ['“Severed Signals” is in Stremio Origin’s Continue Watching']);
    assert.deepEqual(t.receiver.got, []);
  }));

  test('Play From Beginning, paired: no trailer, the episode from its start through the receiver, and "Playing"; a running app isn\'t closed', () => withService({
    env: { HOMEPLUS_PREVIEW_RUNNING: ORIGIN }
  }, async (t) => {
    const r = await t.resume({ id: 'tt0000000', fromStart: true });
    assert.equal(r.status, 200);
    assert.equal(r.json.returnValue, true);
    assert.deepEqual(t.launches(), [{ id: ORIGIN, params: { cast: 1 } }]);
    await until(() => t.played().length, 5000, 'playbest');
    const m = t.played()[0];
    assert.equal(m.title, 'Severed Signals');
    assert.equal(m.pos, 0, 'from its start');
    assert.deepEqual([m.meta.type, m.meta.id, m.meta.vid, m.meta.season, m.meta.episode], ['series', 'tt0000000', 'tt0000000:1:3', 1, 3]);
    assert.match(m.meta.background, /^https:\/\/images\.metahub\.space\//, 'the pictures as Stremio has them, not Home+\'s copies');
    await until(() => t.toasts().length, 5000, 'the toast');
    assert.deepEqual(t.toasts(), ['Playing “Severed Signals”']);
    assert.deepEqual(t.calls('closeByAppId'), [], 'its receiver takes it as it is');
  }));

  test('Play From Beginning of a film: a film is its own video', () => withService({}, async (t) => {
    assert.equal((await t.resume({ id: 'tt0000001', fromStart: true })).status, 200);
    await until(() => t.played().length, 5000, 'playbest');
    assert.equal(t.played()[0].pos, 0);
    assert.equal(t.played()[0].meta.vid, 'tt0000001');
    await until(() => t.toasts().length, 5000, 'the toast');
    assert.deepEqual(t.toasts(), ['Playing “The Long Orbit”']);
  }));

  test('two titles from their start: one hello, so its "Phone connected" shows once', () => withService({}, async (t) => {
    await t.resume({ id: 'tt0000000', fromStart: true });
    await until(() => t.played().length, 5000, 'the first');
    await t.resume({ id: 'tt0000002', fromStart: true });
    await until(() => t.played().length === 2, 5000, 'the second');
    assert.equal(t.receiver.got.filter((m) => m.t === 'hello').length, 1);
  }));

  test('from its start, with a token it no longer knows: forgotten, and the toast says to pair them again', () => withService({ rx: { tokens: [] } }, async (t) => {
    assert.equal((await t.resume({ id: 'tt0000000', fromStart: true })).status, 200);
    await until(() => t.toasts().length, 5000, 'the toast');
    assert.deepEqual(t.toasts(), ['Stremio Origin no longer knows Home+. Pair them again in Home+’s Settings → Accounts.']);
    assert.equal(t.config().stremioOriginToken, undefined);
    assert.equal(t.played().length, 0);
  }));

  test('from its start, the receiver not answering: the app stays open, with today\'s toast', () => withService({ env: { HOMEPLUS_STREMIO_ORIGIN_REACH_MS: '600' } }, async (t) => {
    await t.receiver.close();
    assert.equal((await t.resume({ id: 'tt0000000', fromStart: true })).status, 200);
    await until(() => t.toasts().length, 5000, 'the toast');
    await sleep(300);
    assert.deepEqual(t.toasts(), ['“Severed Signals” is in Stremio Origin’s Continue Watching']);
  }));

  test('the LG Store\'s Stremio, or a title that isn\'t in the list: refused, and nothing opens', () => withService({}, async (t) => {
    assert.equal((await t.resume({ app: 'stremio', id: 'tt0000000' })).status, 400);
    assert.equal((await t.resume({ id: 'tt9999999' })).status, 404);
    assert.equal((await t.resume({ id: 'tt9999999', fromStart: true })).status, 404);
    assert.deepEqual(t.launches(), []);
  }));
});

describe('Pairing with Stremio Origin', { concurrency: true }, () => {
  test('it opens and shows its code; a wrong code can be typed again; the right one pairs Home+, and Accounts says so', () => withService({ paired: false }, async (t) => {
    assert.deepEqual((await t.get('/api/stremio-origin/status')).json, { paired: false, pairing: false, asking: false });
    const r = await t.post('/api/stremio-origin/pair');
    assert.equal(r.status, 200);
    assert.deepEqual(t.launches(), [{ id: ORIGIN }]);
    await until(() => t.receiver.pairing, 5000, 'its code');
    assert.equal((await t.get('/api/stremio-origin/status')).json.pairing, true);
    await until(() => t.toasts().length, 5000, 'the hint');
    assert.deepEqual(t.toasts(), [HINT]);
    assert.deepEqual((await t.post('/api/stremio-origin/code', { code: '0000' })).json, { error: 'wrong' });
    assert.deepEqual((await t.post('/api/stremio-origin/code', { code: t.receiver.CODE })).json, { paired: true });
    assert.equal(t.config().stremioOriginToken, t.receiver.tokens[0]);
    const list = (await t.get('/api/continue')).json;
    assert.equal(list.stremioOrigin.paired, true);
    assert.equal((await t.resume({ id: 'tt0000000', fromStart: true })).status, 200);
    await until(() => t.played().length, 5000, 'playbest');
    assert.equal(t.receiver.got.filter((m) => m.t === 'hello').length, 1, 'on the connection it paired on');
  }));

  test('cancelled: the code leaves its screen; unpaired: the token is forgotten', () => withService({ paired: false }, async (t) => {
    await t.post('/api/stremio-origin/pair');
    await until(() => t.receiver.pairing, 5000, 'its code');
    await t.post('/api/stremio-origin/cancel');
    await until(() => !t.receiver.pairing, 5000, 'the code to go');
    assert.deepEqual((await t.post('/api/stremio-origin/code', { code: t.receiver.CODE })).json, { error: 'expired' });
    await t.post('/api/stremio-origin/pair');
    await until(() => t.receiver.pairing, 5000, 'its code again');
    assert.deepEqual((await t.post('/api/stremio-origin/code', { code: t.receiver.CODE })).json, { paired: true });
    assert.deepEqual((await t.post('/api/stremio-origin/forget')).json, { paired: false, pairing: false, asking: false });
    assert.equal(t.config().stremioOriginToken, undefined);
  }));

  test('no answer from it: the toast over it says so, in place of the hint', () => withService({ paired: false, env: { HOMEPLUS_STREMIO_ORIGIN_REACH_MS: '600' } }, async (t) => {
    await t.receiver.close();
    assert.equal((await t.post('/api/stremio-origin/pair')).status, 200);
    await until(() => t.toasts().length, 5000, 'the toast');
    await sleep(300);
    assert.deepEqual(t.toasts(), ['Stremio Origin didn’t answer Home+. Open it once, then try again.']);
  }));

  test('only POST pairs, and only its five paths', () => withService({ paired: false }, async (t) => {
    assert.equal((await t.get('/api/stremio-origin/pair')).status, 405);
    assert.equal((await t.post('/api/stremio-origin/other')).status, 404);
    assert.deepEqual(t.launches(), []);
  }));
});
