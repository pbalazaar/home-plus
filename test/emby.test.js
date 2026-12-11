/* Emby: signing in with a user name and password, its list, and signing out, against a stand-in server. What it
 * shares with Jellyfin (media-server.js: the list's minute, an outage) is tested with Jellyfin's. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const dgram = require('dgram');
const { EventEmitter } = require('events');
const { mockServer, configStore, quiet, last } = require('./helpers');
const createEmby = require('../service/emby');

const MIN = 600000000; /* Emby times are 100 ns ticks: one minute */
const PASSWORD = 'a pass&word with "quotes" ';
const EPISODE = {
  Id: 'e1', Type: 'Episode', Name: 'Pilot', SeriesName: 'Show', ParentIndexNumber: 1, IndexNumber: 2,
  RunTimeTicks: 50 * MIN, UserData: { PlaybackPositionTicks: 20 * MIN },
  ImageTags: { Primary: 'p1' }, ParentBackdropItemId: 'show1', ParentBackdropImageTags: ['bk1']
};
const NEXT = { Id: 'e2', Type: 'Episode', Name: 'Next', SeriesName: 'Show', ParentIndexNumber: 1, IndexNumber: 3,
  RunTimeTicks: 50 * MIN, UserData: { PlaybackPositionTicks: 0 }, ImageTags: { Primary: 'p2' } };

/* A stand-in Emby server; mode changes how it behaves. */
let server, mode;
test.before(async () => {
  server = await mockServer((req, url, body) => {
    if (mode.answer) return mode.answer;
    if (url.pathname === '/emby/Users/AuthenticateByName') {
      const sent = JSON.parse(body);
      if (!sent.Username) return { status: 400, type: 'text/plain', body: 'Value cannot be null. (Parameter \'name\')' };
      if (sent.Username !== 'ann' || sent.Pw !== PASSWORD) return { status: 401, type: 'text/plain', body: 'Invalid username or password entered.' };
      return { json: { AccessToken: 'tok', ServerId: 's1', User: { Id: 'u1', Name: 'Ann' } } };
    }
    if (!/Token="tok"/.test(req.headers['x-emby-authorization'] || '')) return { status: 401, json: {} };
    if (url.pathname === '/emby/Sessions/Logout') return { status: 204, body: '' };
    if (mode.expired) return { status: 401, json: {} };
    if (url.pathname === '/emby/Users/u1/Items/Resume') return { json: { Items: [EPISODE] } };
    if (url.pathname === '/emby/Shows/NextUp') return { json: { Items: [EPISODE, NEXT] } };
    return null;
  });
});
test.after(() => server.close());
test.beforeEach(() => {
  mode = {};
  server.hits.length = 0;
});

const signedIn = () => ({ emby: { url: server.base, name: 'Emby', userId: 'u1', user: 'Ann', token: 'tok' }, embyDevice: 'dev1', embyServer: server.base });
function makeEmby(cfg, log) {
  const store = configStore(cfg || {});
  return { emby: createEmby({ readConfig: store.readConfig, writeConfig: store.writeConfig, log: log || quiet, version: 'test' }), store };
}
const signIn = (emby, o) => emby.signIn(Object.assign({ url: server.base, user: 'ann', password: PASSWORD }, o));

/* a network where the servers given answer the question asked on it: returns what was asked */
function network(t, answers) {
  const asked = [];
  t.mock.method(dgram, 'createSocket', () => {
    const sock = new EventEmitter();
    sock.bind = (cb) => setImmediate(cb);
    sock.setBroadcast = () => {};
    sock.close = () => {};
    sock.send = (msg, port, address) => {
      asked.push([String(msg), port, address]);
      for (const a of answers) setImmediate(() => sock.emit('message', Buffer.from(JSON.stringify(a))));
    };
    return sock;
  });
  return asked;
}

test('emby: signing in keeps the server\'s token, and the password nowhere', async () => {
  const said = [];
  const { emby, store } = makeEmby({}, (...what) => said.push(what.join(' ')));
  assert.equal(emby.status().connected, false);
  await signIn(emby);
  assert.equal(server.hits.length, 1);
  const [hit] = server.hits;
  assert.deepEqual([hit.method, hit.path, hit.query.toString()], ['POST', '/emby/Users/AuthenticateByName', ''], 'the password isn\'t in the address');
  assert.deepEqual(JSON.parse(hit.body), { Username: 'ann', Pw: PASSWORD });
  assert.match(hit.headers['x-emby-authorization'], /^MediaBrowser Client="Home\+", Device="LG TV", DeviceId="[0-9a-f]{16}", Version="test"$/);
  const cfg = store.get();
  assert.deepEqual(cfg.emby, { url: server.base, name: 'Emby', userId: 'u1', user: 'Ann', token: 'tok' });
  assert.equal(emby.status().connected, true);
  assert.equal(emby.status().user, 'Ann');
  for (const [where, what] of [['the config', JSON.stringify(cfg)], ['the log', said.join('\n')], ['its status', JSON.stringify(emby.status())]]) {
    assert.ok(what.indexOf('pass&word') < 0, `${where} has the password: ${what}`);
  }
  assert.ok(said.length > 0 && said.join('\n').indexOf('tok') < 0, 'nor does the log have the token');
});

test('emby: a user without a password signs in too', async () => {
  mode.answer = { json: { AccessToken: 'tok', User: { Id: 'u2', Name: 'Guest' } } };
  const { emby, store } = makeEmby();
  await signIn(emby, { user: 'guest', password: '' });
  assert.deepEqual(JSON.parse(last(server.hits).body), { Username: 'guest', Pw: '' });
  assert.equal(store.get().emby.user, 'Guest');
  mode.answer = { json: { AccessToken: 'tok', User: { Id: 'u2' } } };
  await signIn(emby, { user: 'guest', password: '' });
  assert.equal(emby.status().user, 'guest', 'as it was typed, when the server doesn\'t say');
});

test('emby: what went wrong is told apart, and nothing is kept', async () => {
  const said = [];
  const { emby, store } = makeEmby({}, (...what) => said.push(what.join(' ')));
  await assert.rejects(signIn(emby, { password: 'wrong' }), /Wrong user name or password/);
  server.hits.length = 0;
  await assert.rejects(signIn(emby, { user: '' }), /Wrong user name or password/);
  assert.equal(server.hits.length, 0, 'the password isn\'t sent without a user name');
  await assert.rejects(signIn(emby, { url: 'den:8096' }), /must start with http/);
  await assert.rejects(signIn(emby, { url: '' }), /valid server URL/);
  await assert.rejects(signIn(emby, { url: 'http://127.0.0.1:1' }), /couldn’t reach that server/);
  for (const answer of [{ status: 404, json: {} }, { status: 200, type: 'text/html', body: '<html>' }, { json: {} }, { json: { AccessToken: 'tok' } }, { json: { AccessToken: 'tok', User: {} } }]) {
    mode.answer = answer;
    await assert.rejects(signIn(emby), /doesn’t look like an Emby server/, JSON.stringify(answer));
  }
  mode.answer = { status: 500, json: {} };
  await assert.rejects(signIn(emby), /couldn’t sign in there \(500\)/);
  mode.answer = { status: 302, headers: { Location: `${server.base}/elsewhere` }, body: '' };
  server.hits.length = 0;
  await assert.rejects(signIn(emby), /couldn’t sign in there \(302\)/);
  assert.equal(server.hits.length, 1, 'a redirect isn\'t followed: the password goes to the address given, and nowhere else');
  assert.equal(store.get().emby, undefined);
  assert.equal(store.get().embyServer, undefined, 'an address that didn\'t work isn\'t suggested next time');
  assert.ok(said.join('\n').indexOf('pass&word') < 0, 'the password isn\'t in the log');
});

test('emby: a sign-in that fails leaves the one there was', async () => {
  const { emby, store } = makeEmby(signedIn());
  await assert.rejects(signIn(emby, { password: 'wrong' }));
  assert.deepEqual(store.get().emby, signedIn().emby);
});

test('emby: an address copied from the browser Emby is open in', async () => {
  for (const end of ['/', '/web/index.html#!/home', '/web/index.html?x=1#!/home', '/emby', '/emby/', '/emby/web/index.html', '/WEB']) {
    const { emby, store } = makeEmby();
    await signIn(emby, { url: `  ${server.base}${end} ` });
    assert.equal(store.get().emby.url, server.base, end);
  }
  const { emby, store } = makeEmby();
  mode.answer = { json: { AccessToken: 'tok', User: { Id: 'u1', Name: 'Ann' } } };
  await signIn(emby, { url: `${server.base}/media/` });
  assert.equal(store.get().emby.url, `${server.base}/media`, 'a folder a proxy has it under is part of it');
  assert.equal(last(server.hits).path, '/media/emby/Users/AuthenticateByName');
});

test('emby: what you\'re partway through, then the next episodes, from its own routes', async () => {
  const { emby } = makeEmby(signedIn());
  const items = await emby.items();
  assert.deepEqual(items.map((it) => [it.id, it.source]), [['e1', 'emby'], ['e2', 'emby']]);
  assert.deepEqual(server.hits.map((h) => h.path), ['/emby/Users/u1/Items/Resume', '/emby/Shows/NextUp']);
  assert.equal(items[0].name, 'Show');
  assert.equal(items[0].progress, 0.4);
  assert.equal(items[0].background, `${server.base}/emby/Items/show1/Images/Backdrop?maxWidth=1920&quality=85&tag=bk1&api_key=tok`);
  assert.equal(items[0].thumbnail, `${server.base}/emby/Items/e1/Images/Primary?maxWidth=480&quality=85&tag=p1&api_key=tok`);
});

test('emby: not signed in, it has nothing and asks nobody', async () => {
  const { emby } = makeEmby();
  assert.deepEqual(await emby.items(), []);
  assert.equal(server.hits.length, 0);
});

test('emby: a token the server turns down signs out', async () => {
  mode.expired = true;
  const { emby, store } = makeEmby(signedIn());
  assert.deepEqual(await emby.items(), []);
  assert.equal(store.get().emby, undefined);
  assert.equal(emby.status().connected, false);
});

test('emby: signing out ends the session on the server too, and keeps its address for next time', async () => {
  const { emby, store } = makeEmby(signedIn());
  assert.equal((await emby.disconnect()).connected, false);
  const logout = last(server.hits);
  assert.deepEqual([logout.method, logout.path], ['POST', '/emby/Sessions/Logout']);
  assert.match(logout.headers['x-emby-authorization'], /Token="tok"/);
  assert.equal(store.get().emby, undefined);
  assert.equal(await emby.suggest(), server.base);
});

test('emby: the address to suggest is the last one signed in at, else a server\'s on the network', async (t) => {
  const asked = network(t, [{ Id: 'tv', Address: 'http://127.0.0.1:8096', Name: 'This TV' }, { Id: 'a', Address: 'http://192.168.1.20:8096/', Name: 'Den' }]);
  assert.equal(await makeEmby({ embyServer: 'http://den:8096' }).emby.suggest(), 'http://den:8096');
  assert.deepEqual(asked, [], 'it isn\'t looked for');
  assert.equal(await makeEmby().emby.suggest(), 'http://192.168.1.20:8096', 'never one answering from this TV');
  assert.deepEqual(asked, [['who is EmbyServer?', 7359, '255.255.255.255']]);
});

test('emby: with no server on the network, there\'s no address to suggest', async (t) => {
  network(t, []);
  assert.equal(await makeEmby().emby.suggest(), '');
});
