/* YouTube's Top Shelf from the owner's subscriptions (service/youtube.js), against a stand-in Google: its OAuth
 * endpoints (the device sign-in, renewals, revoking) and the three lists of the Data API it reads. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { URLSearchParams } = require('url');
const { rmSync } = require('../service/remove'); /* (runtime.test.js runs this file on the TV's Node too: no fs.rmSync before 14.14) */
const { mockServer, configStore, quiet, until, freshRequire, startService } = require('./helpers');

const APP = 'youtube.leanback.v4';
const CLIENT = '123-abc.apps.googleusercontent.com';
const SCOPE = 'https://www.googleapis.com/auth/youtube.readonly';
const MIN = 60 * 1000, HOUR = 60 * MIN;
const DEVICE = { device_code: 'device-1', user_code: 'WXYZ-ABCD', verification_url: 'https://www.google.com/device',
  expires_in: 1800, interval: 0.01 };
const channel = (c) => `UC${c.repeat(22)}`;
const form = (body) => {
  const o = {};
  new URLSearchParams(body).forEach((v, k) => { o[k] = v; });
  return o;
};

/* Google, as a world: subs (the subscriptions' channel ids, in YouTube's order; page of them at a time), channels
 * (by id: { title, long: whether it has a long-form list, unreadable: its lists answer 403 playlistItemsNotAccessible,
 * videos: [{ id, hours: since it came out, seconds, live,
 * gone, title, description, thumbnails }], newest first }), token (the access token the API takes; tokenFor(list)
 * instead), refuse (every list: 403 quotaExceeded) and oauth (by endpoint, form => its answer). */
function google(world) {
  const now = Date.now();
  const error = (status, reason) => ({ status, json: { error: { code: status, errors: [{ reason }] } } });
  return (req, url, body) => {
    const p = url.pathname, q = url.searchParams;
    const oauth = (world.oauth || {})[p.slice(1)];
    if (oauth) return oauth(form(body));
    if (!p.startsWith('/youtube/v3/')) return null;
    const name = p.slice('/youtube/v3/'.length);
    if (req.headers.authorization !== `Bearer ${world.tokenFor ? world.tokenFor(name) : world.token || 'access-1'}`) return error(401, 'authError');
    if (world.refuse) return error(403, 'quotaExceeded');
    if (name === 'subscriptions') {
      const per = world.page || 50, at = Number(q.get('pageToken') || 0);
      return { json: Object.assign({ items: world.subs.slice(at, at + per).map((channelId) => ({ snippet: { resourceId: { kind: 'youtube#channel', channelId } } })) },
        at + per < world.subs.length ? { nextPageToken: String(at + per) } : {}) };
    }
    if (name === 'playlistItems') {
      const list = q.get('playlistId'), long = list.startsWith('UULF');
      const c = world.channels[`UC${list.slice(long ? 4 : 2)}`];
      if (c && c.unreadable) return error(403, 'playlistItemsNotAccessible');
      if (!c || (long && !c.long)) return error(404, 'playlistNotFound');
      return { json: { items: c.videos.slice(0, Number(q.get('maxResults'))).map((v) => ({
        contentDetails: { videoId: v.id, videoPublishedAt: new Date(now - v.hours * HOUR).toISOString() } })) } };
    }
    if (name === 'videos') {
      const ids = q.get('id').split(','), items = [];
      for (const k of Object.keys(world.channels)) {
        for (const v of world.channels[k].videos) {
          if (ids.indexOf(v.id) < 0 || v.gone) continue;
          items.push({ id: v.id, snippet: { title: v.title || `Video ${v.id}`, channelTitle: world.channels[k].title,
            description: v.description || '', liveBroadcastContent: v.live || 'none',
            thumbnails: v.thumbnails || { default: { url: `https://i.ytimg.com/vi/${v.id}/default.jpg` },
              maxres: { url: `https://i.ytimg.com/vi/${v.id}/maxresdefault.jpg` } } },
          contentDetails: { duration: v.live ? 'P0D' : `PT${Math.floor(v.seconds / 60)}M${v.seconds % 60}S` } });
        }
      }
      return { json: { items } };
    }
    return null;
  };
}

let server, route = () => null, createYouTube;
const serve = (world) => { route = google(world); return world; };
const settle = () => new Promise((resolve) => setTimeout(resolve, 300)); /* time for a new list's first requests */
const since = (start, path) => server.hits.slice(start).filter((h) => !path || h.path === path);
test.before(async () => {
  server = await mockServer((req, url, body) => route(req, url, body));
  process.env.HOMEPLUS_GOOGLE_OAUTH = server.base;
  process.env.HOMEPLUS_YOUTUBE_API = `${server.base}/youtube/v3`;
  createYouTube = freshRequire('../service/youtube');
});
test.after(() => server.close());

function make(store, emitted, logs) {
  return createYouTube(Object.assign({}, store, {
    log: logs ? (...a) => logs.push(a.join(' ')) : quiet,
    emit: (e) => { if (emitted) emitted.push(e); }
  }));
}
const signedIn = (extra) => configStore(Object.assign({ youtubeClientId: CLIENT, youtubeClientSecret: 'GOCSPX-secret',
  youtubeAccess: 'access-1', youtubeRefresh: 'refresh-1', youtubeExpires: Date.now() + HOUR }, extra));
const ids = (shelf) => (shelf ? shelf.items.map((i) => i.id) : []);

test('youtube: signing in shows Google’s code and asks only to read; the client’s secret goes to the token endpoint alone', async () => {
  let polls = 0;
  serve({ subs: [], channels: {}, oauth: {
    'device/code': () => ({ json: DEVICE }),
    token: () => (++polls < 3 ? { status: 428, json: { error: 'authorization_pending', error_description: 'Precondition Required' } }
      : { json: { access_token: 'access-1', refresh_token: 'refresh-1', expires_in: 3599, scope: SCOPE, token_type: 'Bearer' } })
  } });
  const store = configStore();
  const yt = make(store);
  assert.deepEqual(yt.status(), { configured: false, connected: false, pending: null, error: '' });
  yt.setup(` ${CLIENT} `, ' GOCSPX-secret ');
  const start = server.hits.length;
  assert.deepEqual(await yt.startDevice(), { configured: true, connected: false,
    pending: { code: 'WXYZ-ABCD', url: 'google.com/device' }, error: '' });
  await until(() => yt.status().connected, 3000, 'the sign-in');
  assert.equal(yt.status().pending, null);
  assert.deepEqual(since(start, '/device/code').map((h) => form(h.body)), [{ client_id: CLIENT, scope: SCOPE }]);
  const polled = since(start, '/token').map((h) => form(h.body));
  assert.equal(polled.length, 3, 'asked till the code was entered');
  for (const f of polled) {
    assert.deepEqual(f, { client_id: CLIENT, client_secret: 'GOCSPX-secret', device_code: 'device-1',
      grant_type: 'urn:ietf:params:oauth:grant-type:device_code' });
  }
  const cfg = store.get();
  assert.equal(cfg.youtubeAccess, 'access-1');
  assert.equal(cfg.youtubeRefresh, 'refresh-1');
  assert.ok(Math.abs(cfg.youtubeExpires - (Date.now() + 3599 * 1000)) < 5000);
  await until(() => since(start, '/youtube/v3/subscriptions').length, 3000, 'the first list, at once');
  for (const h of since(start).filter((x) => x.path !== '/token')) {
    assert.ok(!JSON.stringify([h.body, String(h.query), h.headers]).includes('GOCSPX-secret'), h.path);
  }
});

test('youtube: a no on the phone, a wrong client or secret, too many sign-ins or a code that ran out ends the sign-in, saying what to do', async () => {
  const cases = [
    { at: 'token', status: 403, json: { error: 'access_denied', error_description: 'Forbidden' },
      error: 'You said no on your phone, so YouTube isn’t connected' },
    { at: 'token', status: 401, json: { error: 'invalid_client', error_description: 'Unauthorized' },
      error: 'Google didn’t take the client’s secret. Paste it again on the keys page' },
    { at: 'token', status: 400, json: { error: 'expired_token' }, error: '' }, /* (the launcher says the code ran out) */
    { at: 'device/code', status: 401, json: { error: 'invalid_client', error_description: 'Invalid client type.' },
      error: 'Google doesn’t know that client. It must be a “TVs and Limited Input devices” client' },
    { at: 'device/code', status: 400, json: { error: 'invalid_scope' },
      error: 'That client can’t sign in on a TV. Make it a “TVs and Limited Input devices” client' },
    { at: 'device/code', status: 403, json: { error_code: 'rate_limit_exceeded' },
      error: 'Google has had too many sign-ins from this client. Try again later' }
  ];
  for (const c of cases) {
    const what = `${c.at}: ${c.json.error || c.json.error_code}`;
    const refused = { status: c.status, json: c.json };
    serve({ subs: [], channels: {}, oauth: {
      'device/code': () => (c.at === 'device/code' ? refused : { json: DEVICE }),
      token: () => refused
    } });
    const store = configStore({ youtubeClientId: CLIENT, youtubeClientSecret: 'GOCSPX-secret' });
    const yt = make(store);
    const shown = await yt.startDevice();
    if (c.at === 'token') {
      assert.equal(shown.pending.code, 'WXYZ-ABCD', what);
      await until(() => !yt.status().pending, 3000, `the end of the sign-in (${what})`);
    }
    assert.deepEqual(yt.status(), { configured: true, connected: false, pending: null, error: c.error }, what);
    assert.equal(store.get().youtubeAccess, undefined, what);
  }
});

test('youtube: without a client there’s no sign-in to start, nothing is asked of Google, and the Top Shelf isn’t YouTube’s', async () => {
  serve({ subs: [], channels: {} });
  const yt = make(configStore());
  const start = server.hits.length;
  assert.deepEqual(await yt.startDevice(), { configured: false, connected: false, pending: null,
    error: 'YouTube isn’t set up: add its client on the keys page first' });
  assert.equal(await yt.featured(APP), null);
  assert.equal(server.hits.length, start);
});

test('youtube: its Top Shelf is the newest long videos from the subscriptions, newest first', async () => {
  const a = channel('a'), b = channel('b'), c = channel('c');
  serve({ page: 2, subs: [a, 'not-a-channel', b, a, c], channels: {
    [a]: { title: 'Channel A', long: true, videos: [
      { id: 'aaaaaaaaaa1', hours: 3, seconds: 754, title: 'How Stars Die',
        description: 'Every star ends.\nhttps://example.com/sources\n#space #stars\n00:00 Intro\n02:10 Red giants\nHere is how.' },
      { id: 'aaaaaaaaaa2', hours: 30, seconds: 45 }, /* under a minute: a Short, even on the long-form list */
      { id: 'aaaaaaaaaa3', hours: 50, seconds: 3725 },
      { id: 'aaaaaaaaaa4', hours: 60, seconds: 900 } /* a fourth: 3 a channel are asked for */
    ] },
    [b]: { title: 'Channel B', long: false, videos: [ /* no long-form list: all its uploads */
      { id: 'bbbbbbbbbb1', hours: 0.5, seconds: 0, live: 'live' },
      { id: 'bbbbbbbbbb2', hours: 1, seconds: 170 }, /* up to 3 minutes: maybe a Short */
      { id: 'bbbbbbbbbb3', hours: 2, seconds: 240 }
    ] },
    [c]: { title: 'Channel C', long: true, videos: [
      { id: 'cccccccccc1', hours: 0.2, seconds: 0, live: 'upcoming' },
      { id: 'cccccccccc2', hours: 4, seconds: 1800, thumbnails: {
        maxres: { url: 'http://i.ytimg.com/vi/cccccccccc2/maxresdefault.jpg' }, high: { url: 'https://i.ytimg.com/vi/cccccccccc2/hqdefault.jpg' } } },
      { id: 'cccccccccc3', hours: 5, seconds: 600, gone: true } /* deleted since */
    ] }
  } });
  const emitted = [];
  const yt = make(signedIn(), emitted);
  const start = server.hits.length;
  const shelf = await yt.featured(APP);
  assert.equal(shelf.kind, 'subscriptions');
  assert.equal(shelf.provider, '');
  assert.deepEqual(ids(shelf), ['yt:bbbbbbbbbb3', 'yt:aaaaaaaaaa1', 'yt:cccccccccc2', 'yt:aaaaaaaaaa3']);
  assert.deepEqual(shelf.items[1], { id: 'yt:aaaaaaaaaa1', name: 'How Stars Die', type: '', genre: 'Channel A', year: 0, rating: 0,
    overview: 'Every star ends. Here is how.', note: '13 min  ·  3 hours ago',
    background: 'https://i.ytimg.com/vi/aaaaaaaaaa1/maxresdefault.jpg', logo: '' });
  assert.equal(shelf.items[0].note, '4 min  ·  2 hours ago');
  assert.equal(shelf.items[2].background, 'https://i.ytimg.com/vi/cccccccccc2/hqdefault.jpg', 'pictures over https only');
  assert.equal(shelf.items[3].note, '1 hr 2 min  ·  2 days ago');
  assert.deepEqual(emitted, ['featured']);

  const subs = since(start, '/youtube/v3/subscriptions');
  assert.deepEqual(subs.map((h) => h.query.get('pageToken')), [null, '2', '4']);
  for (const h of subs) assert.deepEqual(['part', 'mine', 'maxResults'].map((k) => h.query.get(k)), ['snippet', 'true', '50']);
  const lists = since(start, '/youtube/v3/playlistItems');
  assert.deepEqual(lists.map((h) => h.query.get('playlistId')).sort(),
    [`UULF${'a'.repeat(22)}`, `UULF${'b'.repeat(22)}`, `UU${'b'.repeat(22)}`, `UULF${'c'.repeat(22)}`].sort());
  for (const h of lists) assert.deepEqual(['part', 'maxResults'].map((k) => h.query.get(k)), ['contentDetails', '3']);
  const videos = since(start, '/youtube/v3/videos');
  assert.equal(videos.length, 1);
  assert.equal(videos[0].query.get('part'), 'snippet,contentDetails');
  assert.deepEqual(videos[0].query.get('id').split(','), ['cccccccccc1', 'bbbbbbbbbb1', 'bbbbbbbbbb2', 'bbbbbbbbbb3', 'aaaaaaaaaa1',
    'cccccccccc2', 'cccccccccc3', 'aaaaaaaaaa2', 'aaaaaaaaaa3']);
  for (const h of since(start)) assert.equal(h.headers.authorization, 'Bearer access-1', h.path);
  assert.equal(await yt.featured('netflix'), null, 'only YouTube’s Top Shelf');
});

test('youtube: at most 15 videos, from the first 200 channels', async () => {
  const subs = Array.from({ length: 205 }, (_, i) => `UC${String(i).padStart(22, '0')}`);
  const channels = {};
  subs.forEach((id, i) => {
    channels[id] = { title: `Channel ${i}`, long: true, videos: [{ id: `v${String(i).padStart(10, '0')}`, hours: i + 1, seconds: 600 }] };
  });
  serve({ subs, channels });
  const emitted = [];
  const yt = make(signedIn(), emitted);
  const start = server.hits.length;
  await yt.featured(APP);
  await until(() => emitted.length, 20000, 'the list');
  assert.deepEqual(ids(await yt.featured(APP)), Array.from({ length: 15 }, (_, i) => `yt:v${String(i).padStart(10, '0')}`));
  assert.equal(since(start, '/youtube/v3/subscriptions').length, 4);
  assert.equal(since(start, '/youtube/v3/playlistItems').length, 200);
  assert.equal(since(start, '/youtube/v3/videos')[0].query.get('id').split(',').length, 50, 'the 50 newest asked about');
});

test('youtube: a channel whose lists can’t be read is passed over', async () => {
  const a = channel('a'), b = channel('b');
  serve({ subs: [b, a], channels: {
    [a]: { title: 'Channel A', long: true, videos: [{ id: 'aaaaaaaaaa1', hours: 1, seconds: 600 }] },
    [b]: { title: 'Channel B', long: true, unreadable: true, videos: [{ id: 'bbbbbbbbbb1', hours: 0.5, seconds: 600 }] }
  } });
  const yt = make(signedIn());
  const start = server.hits.length;
  assert.deepEqual(ids(await yt.featured(APP)), ['yt:aaaaaaaaaa1']);
  assert.deepEqual(since(start, '/youtube/v3/playlistItems').map((h) => h.query.get('playlistId')).sort(),
    [`UULF${'a'.repeat(22)}`, `UULF${'b'.repeat(22)}`, `UU${'b'.repeat(22)}`].sort());
});

test('youtube: the next list waits for what the last one cost: two lists for a channel with no long-form one', async (t) => {
  const subs = Array.from({ length: 100 }, (_, i) => `UC${String(i).padStart(22, '0')}`);
  const channels = {};
  subs.forEach((id, i) => {
    channels[id] = { title: `Channel ${i}`, long: false, videos: [{ id: `v${String(i).padStart(10, '0')}`, hours: i + 1, seconds: 600 }] };
  });
  serve({ subs, channels });
  const emitted = [], logs = [];
  const yt = make(signedIn({ youtubeExpires: Date.now() + 24 * HOUR }), emitted, logs);
  const real = Date.now;
  let shift = 0;
  t.mock.method(Date, 'now', () => real() + shift);
  const start = server.hits.length;
  const lists = () => since(start, '/youtube/v3/playlistItems').length;
  await yt.featured(APP);
  await until(() => emitted.length, 20000, 'the list');
  assert.equal(lists(), 200);
  assert.ok(logs.indexOf('youtube: 15 videos from 100 channels (203 units)') >= 0, logs.join('\n'));
  shift = 40 * MIN; /* 203 units, at 7,000 a day: one list every 42 minutes */
  await yt.featured(APP);
  await settle();
  assert.equal(lists(), 200, 'kept past half an hour');
  shift = 43 * MIN;
  await yt.featured(APP);
  await until(() => logs.indexOf('youtube: 15 videos from 100 channels (201 units)') >= 0, 20000, 'the next list, all of it');
  assert.equal(lists(), 400, 'the subscriptions kept');
});

test('youtube: a list is kept till it’s old, shown while the next one comes, and kept while YouTube refuses', async (t) => {
  const a = channel('a');
  const world = serve({ subs: [a], channels: { [a]: { title: 'Channel A', long: true, videos: [{ id: 'aaaaaaaaaa1', hours: 1, seconds: 600 }] } } });
  const emitted = [], logs = [];
  const yt = make(signedIn({ youtubeExpires: Date.now() + 24 * HOUR }), emitted, logs);
  const real = Date.now;
  let shift = 0;
  t.mock.method(Date, 'now', () => real() + shift);
  const start = server.hits.length;
  const asked = () => since(start).filter((h) => h.path.startsWith('/youtube/')).length;

  assert.deepEqual(ids(await yt.featured(APP)), ['yt:aaaaaaaaaa1']);
  const first = asked();
  shift = 29 * MIN;
  assert.deepEqual(ids(await yt.featured(APP)), ['yt:aaaaaaaaaa1']);
  await settle();
  assert.equal(asked(), first, 'a list under half an hour old is kept');

  world.channels[a].videos.unshift({ id: 'aaaaaaaaaa0', hours: 0, seconds: 900 });
  shift = 31 * MIN;
  assert.deepEqual(ids(await yt.featured(APP)), ['yt:aaaaaaaaaa1'], 'the old list, while the new one comes');
  await until(() => emitted.length === 2, 3000, 'the new list');
  assert.deepEqual(ids(await yt.featured(APP)), ['yt:aaaaaaaaaa0', 'yt:aaaaaaaaaa1']);
  assert.equal(since(start, '/youtube/v3/subscriptions').length, 1, 'the subscriptions are kept for 6 hours');

  world.refuse = true;
  shift = 62 * MIN;
  assert.deepEqual(ids(await yt.featured(APP)), ['yt:aaaaaaaaaa0', 'yt:aaaaaaaaaa1'], 'the last list, while YouTube refuses');
  await until(() => logs.some((l) => l === 'youtube: list not updated: YouTube playlistItems: 403 quotaExceeded'), 3000, 'the refusal');
  const refused = asked();
  shift = 70 * MIN;
  assert.deepEqual(ids(await yt.featured(APP)), ['yt:aaaaaaaaaa0', 'yt:aaaaaaaaaa1']);
  assert.equal(asked(), refused, 'no new try within 10 minutes of a refusal');
  world.refuse = false;
  shift = 73 * MIN;
  await yt.featured(APP);
  await until(() => asked() > refused, 3000, 'a new try');
  assert.deepEqual(emitted, ['featured', 'featured'], 'nothing new to announce');
});

test('youtube: a token that ran out is renewed, and one turned down early is renewed once for all the requests it was in', async () => {
  const subs = 'abcdef'.split('').map(channel), channels = {};
  subs.forEach((id, i) => { channels[id] = { title: `Channel ${i}`, long: true, videos: [{ id: `video00000${i}`, hours: i + 1, seconds: 600 }] }; });
  let issued = 1;
  serve({ subs, channels,
    tokenFor: (list) => (list === 'subscriptions' ? 'access-2' : 'access-3'), /* (access-2 turned down after the first list) */
    oauth: { token: () => ({ json: { access_token: `access-${++issued}`, expires_in: 3599, scope: SCOPE, token_type: 'Bearer' } }) } });
  const store = signedIn({ youtubeExpires: Date.now() - 1000 });
  const yt = make(store);
  const start = server.hits.length;
  assert.equal(ids(await yt.featured(APP)).length, 6);
  const renewal = { client_id: CLIENT, client_secret: 'GOCSPX-secret', refresh_token: 'refresh-1', grant_type: 'refresh_token' };
  assert.deepEqual(since(start, '/token').map((h) => form(h.body)), [renewal, renewal]);
  assert.equal(store.get().youtubeAccess, 'access-3');
  assert.equal(store.get().youtubeRefresh, 'refresh-1', 'Google sends no new refresh token: the old one stays');
  const lists = since(start, '/youtube/v3/playlistItems');
  assert.equal(lists.filter((h) => h.headers.authorization === 'Bearer access-3').length, 6, 'each list again, with the new token');
});

test('youtube: a sign-in Google ended signs Home+ out, keeps the client, and says to sign in again', async () => {
  const a = channel('a');
  serve({ subs: [a], channels: { [a]: { title: 'Channel A', long: true, videos: [] } },
    oauth: { token: () => ({ status: 400, json: { error: 'invalid_grant', error_description: 'Token has been expired or revoked.' } }) } });
  const store = signedIn({ youtubeExpires: 0 });
  const emitted = [];
  const yt = make(store, emitted);
  assert.equal(await yt.featured(APP), null);
  assert.deepEqual(yt.status(), { configured: true, connected: false, pending: null,
    error: 'Google ended the YouTube sign-in. Sign in again in Settings → Accounts' });
  assert.deepEqual(store.get(), { youtubeClientId: CLIENT, youtubeClientSecret: 'GOCSPX-secret' });
  assert.deepEqual(emitted, ['featured'], 'the launcher asks for the Top Shelf again');
});

test('youtube: a video of the list opens in YouTube by its content ID', () => {
  const yt = make(signedIn());
  assert.equal(yt.contentId(APP, 'yt:aaaaaaaaaa1'), 'v=aaaaaaaaaa1');
  assert.equal(yt.contentId(APP, 'yt:a-b_c-d_e-f'), 'v=a-b_c-d_e-f');
  for (const id of ['yt:short', 'yt:aaaaaaaaaa1&list=x', 'yt:aaaaaaaaaa1 ', `rec:${'0'.repeat(40)}`, 'aaaaaaaaaa1', null, undefined, 42]) {
    assert.equal(yt.contentId(APP, id), null, String(id));
  }
  assert.equal(yt.contentId('netflix', 'yt:aaaaaaaaaa1'), null, 'in YouTube only');
});

test('youtube: signing out forgets the sign-in, keeps the client, and ends Home+’s access at Google', async () => {
  serve({ subs: [], channels: {}, oauth: { revoke: () => ({ json: {} }) } });
  const store = signedIn();
  const emitted = [];
  const yt = make(store, emitted);
  const start = server.hits.length;
  assert.deepEqual(yt.disconnect(), { configured: true, connected: false, pending: null, error: '' });
  await until(() => since(start, '/revoke').length, 3000, 'the revoking');
  assert.deepEqual(since(start, '/revoke').map((h) => [form(h.body), h.query.get('token')]), [[{ token: 'refresh-1' }, null]],
    'the token in the body, not the URL');
  assert.deepEqual(store.get(), { youtubeClientId: CLIENT, youtubeClientSecret: 'GOCSPX-secret' });
  assert.deepEqual(emitted, ['featured'], 'the launcher asks for the Top Shelf again');
  assert.equal(await yt.featured(APP), null);
  yt.disconnect();
  assert.deepEqual(emitted, ['featured'], 'signed out already: nothing changed');
});

test('youtube: the keys page’s client is checked and trimmed, and another one forgets the old one’s sign-in', () => {
  const store = signedIn();
  const emitted = [];
  const yt = make(store, emitted);
  assert.throws(() => yt.setup('AIzaSyD-an-api-key', 'x'), /isn’t a Google OAuth Client ID/);
  assert.throws(() => yt.setup(CLIENT, '  '), /needs the client’s secret too/);
  assert.equal(store.get().youtubeAccess, 'access-1');
  assert.deepEqual(yt.setup(` ${CLIENT}`, 'GOCSPX-new '), { configured: true, connected: true, pending: null, error: '' });
  assert.equal(store.get().youtubeClientSecret, 'GOCSPX-new');
  assert.equal(store.get().youtubeRefresh, 'refresh-1', 'the same client keeps its sign-in');
  assert.deepEqual(emitted, []);
  assert.deepEqual(yt.setup('456-def.apps.googleusercontent.com', 'GOCSPX-other'), { configured: true, connected: false, pending: null, error: '' });
  assert.deepEqual(store.get(), { youtubeClientId: '456-def.apps.googleusercontent.com', youtubeClientSecret: 'GOCSPX-other' });
  assert.deepEqual(emitted, ['featured'], 'its Top Shelf, without the old sign-in');
});

test('youtube: a renewal Google answers after a sign-out, or after another client was set, isn’t kept', async () => {
  const a = channel('a'), other = { youtubeClientId: '456-def.apps.googleusercontent.com', youtubeClientSecret: 'GOCSPX-other' };
  const renewed = { json: { access_token: 'access-2', expires_in: 3599, scope: SCOPE, token_type: 'Bearer' } };
  const revoked = { status: 400, json: { error: 'invalid_grant', error_description: 'Token has been expired or revoked.' } };
  const client = { youtubeClientId: CLIENT, youtubeClientSecret: 'GOCSPX-secret' };
  for (const [what, change, answer, left] of [
    ['signed out', (yt) => yt.disconnect(), renewed, client],
    ['signed out, and the revoking got to Google first', (yt) => yt.disconnect(), revoked, client],
    ['another client', (yt) => yt.setup(other.youtubeClientId, other.youtubeClientSecret), renewed, other]]) {
    let answered;
    const renewal = new Promise((resolve) => { answered = resolve; });
    serve({ subs: [a], channels: { [a]: { title: 'Channel A', long: true, videos: [{ id: 'videoA00000', hours: 1, seconds: 600 }] } },
      token: 'access-2', oauth: { token: () => renewal, revoke: () => ({ json: {} }) } });
    const store = signedIn({ youtubeExpires: 0 });
    const emitted = [];
    const yt = make(store, emitted);
    const start = server.hits.length;
    const shelf = yt.featured(APP);
    await until(() => since(start, '/token').length, 3000, 'the renewal');
    change(yt);
    answered(answer);
    assert.equal(await shelf, null, what);
    assert.deepEqual(store.get(), left, `${what}: nothing of the old sign-in comes back`);
    assert.deepEqual(yt.status(), { configured: true, connected: false, pending: null, error: '' }, `${what}: not one Google ended`);
    assert.deepEqual(emitted, ['featured'], `${what}: its Top Shelf, once, without them`);
    assert.equal(since(start, '/youtube/v3/subscriptions').length, 0, `${what}: nothing asked of YouTube with it`);
  }
});

test('youtube: a list YouTube sends after a sign-out isn’t kept for the next sign-in', async () => {
  const a = channel('a'), b = channel('b');
  for (const held of ['/youtube/v3/subscriptions', '/youtube/v3/videos']) {
    const world = serve({ subs: [a], channels: {
      [a]: { title: 'Channel A', long: true, videos: [{ id: 'videoA00000', hours: 1, seconds: 600 }] },
      [b]: { title: 'Channel B', long: true, videos: [{ id: 'videoB00000', hours: 1, seconds: 600 }] }
    }, oauth: {
      revoke: () => ({ json: {} }),
      'device/code': () => ({ json: DEVICE }),
      token: () => ({ json: { access_token: 'access-2', refresh_token: 'refresh-2', expires_in: 3599, scope: SCOPE, token_type: 'Bearer' } })
    } });
    const answer = route; /* (Google, with the answer to `held` kept till it's let go) */
    let release;
    const released = new Promise((resolve) => { release = resolve; });
    route = async (req, url, body) => { if (url.pathname === held) await released; return answer(req, url, body); };
    const store = signedIn();
    const emitted = [];
    const yt = make(store, emitted);
    const start = server.hits.length;
    const shelf = yt.featured(APP);
    await until(() => since(start, held).length, 3000, held);
    yt.disconnect();
    release();
    assert.equal(await shelf, null, held);
    assert.deepEqual(emitted, ['featured'], `${held}: no new list for the old sign-in`);
    Object.assign(world, { subs: [b], token: 'access-2' }); /* another account signs in */
    await yt.startDevice();
    await until(() => emitted.length > 1, 3000, 'the new sign-in’s list');
    assert.deepEqual(ids(await yt.featured(APP)), ['yt:videoB00000'], `${held}: the new account’s subscriptions`);
  }
});

test('youtube: lengths, ages, synopses and cuts', () => {
  const { duration, playTime, age, blurb, fit } = createYouTube;
  assert.equal(duration('PT1H2M3S'), 3723);
  assert.equal(duration('PT45S'), 45);
  assert.equal(duration('P1DT2H'), 93600);
  assert.equal(duration('P0D'), 0);
  assert.equal(duration('nonsense'), 0);
  assert.equal(duration(undefined), 0);
  assert.equal(playTime(20), '1 min');
  assert.equal(playTime(61), '1 min');
  assert.equal(playTime(59 * 60), '59 min');
  assert.equal(playTime(3600), '1 hr');
  assert.equal(playTime(2 * 3600 + 5 * 60), '2 hr 5 min');
  assert.equal(age(10 * 1000), 'Just now');
  assert.equal(age(-5000), 'Just now', 'a clock a little behind');
  assert.equal(age(MIN), '1 minute ago');
  assert.equal(age(59 * MIN), '59 minutes ago');
  assert.equal(age(HOUR), '1 hour ago');
  assert.equal(age(23 * HOUR), '23 hours ago');
  assert.equal(age(24 * HOUR), '1 day ago');
  assert.equal(age(6 * 24 * HOUR), '6 days ago');
  assert.equal(age(7 * 24 * HOUR), '1 week ago');
  assert.equal(age(30 * 24 * HOUR), '4 weeks ago');
  assert.equal(age(45 * 24 * HOUR), '1 month ago');
  assert.equal(age(400 * 24 * HOUR), '1 year ago');
  assert.equal(blurb('Subscribe!\nhttps://x.y/z\nwww.shop.example\n#a #b\n0:00 Intro\n(1:23) Part two\nThe end.'), 'Subscribe! The end.');
  assert.equal(blurb('#c#d\n#e and more\nThe end.'), '#e and more The end.', 'a line of hashtags goes, one with words stays');
  assert.equal(blurb(''), '');
  const lines = Array.from({ length: 10 }, (_, i) => `Line ${i}: ${'x'.repeat(50)}.`);
  assert.equal(blurb(lines.join('\n')), lines.slice(0, 5).join(' '), 'about 300 characters, in whole lines');
  assert.equal(Buffer.byteLength(blurb('y'.repeat(500))), 400);
  assert.equal(fit('short', 10), 'short');
  assert.equal(fit('abc def', 6), 'abc…');
  assert.equal(fit('ééé', 5), 'é…', 'cut between characters');
  assert.ok(Buffer.byteLength(fit('😀'.repeat(100), 190)) <= 190);
});

/* The service on the preview's stand-in TV and Google (tools/native-preview/harness.js: HOMEPLUS_PREVIEW_YOUTUBE) */
test('youtube api: its Top Shelf through the service, a video opened in YouTube, signing out and a new code', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-youtube-api-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix,youtube.leanback.v4|YouTube');
  const log = path.join(d, 'luna.log');
  const s = await startService(d, { HOMEPLUS_PREVIEW_YOUTUBE: '1', HOMEPLUS_PREVIEW_LUNA_LOG: log });
  const launches = () => fs.readFileSync(log, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l))
    .filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params);
  try {
    const shelf = (await s.call('GET', `/api/featured?app=${APP}`)).json;
    assert.equal(shelf.kind, 'subscriptions');
    assert.deepEqual(shelf.items.map((i) => i.name), ['What Happens to Light Near a Black Hole', 'The Perfect Loaf, Explained',
      'Building a Cabin by Hand: Year One', 'Three Days on the Coastal Path', 'Wiring the Workshop'], 'no Short, nothing live');
    assert.equal(shelf.items[0].genre, 'Low Orbit');
    assert.equal(shelf.items[0].note, '14 min  ·  3 hours ago');
    assert.match(shelf.items[0].background, /^\/img\/[0-9a-f]{16}$/, 'its pictures come through the service');

    const opened = await s.call('POST', '/api/launch', { body: { id: APP, recommendationId: shelf.items[0].id, toast: 'Search for it in YouTube' } });
    assert.equal(opened.json.returnValue, true);
    assert.deepEqual(launches(), [{ id: APP, replaceParams: { deeplinkingParams: { target: '$CONTENTID', value: 'v=previewvid0' } } }]);

    assert.deepEqual((await s.call('GET', '/api/youtube/status')).json, { configured: true, connected: true, pending: null, error: '' });
    assert.equal((await s.call('GET', '/api/continue?source=stremio')).json.youtube.connected, true, 'for Settings -> Accounts');
    assert.deepEqual((await s.call('POST', '/api/youtube/disconnect')).json, { configured: true, connected: false, pending: null, error: '' });
    const after = (await s.call('GET', `/api/featured?app=${APP}`)).json;
    assert.notEqual(after.kind, 'subscriptions', 'signed out: not your subscriptions');
    assert.deepEqual((await s.call('POST', '/api/youtube/link')).json, { configured: true, connected: false,
      pending: { code: 'HPL-STV-QRCD', url: 'google.com/device' }, error: '' });
  } finally {
    await s.stop();
    rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('youtube api: YouTube AdFree without deeplinkingParams opens a video via contentTarget params', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-youtube-adfree-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix,youtube.leanback.v4|YouTube');
  const log = path.join(d, 'luna.log');
  const s = await startService(d, { HOMEPLUS_PREVIEW_YOUTUBE: 'adfree', HOMEPLUS_PREVIEW_LUNA_LOG: log });
  const events = () => fs.readFileSync(log, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l));
  try {
    const shelf = (await s.call('GET', `/api/featured?app=${APP}`)).json;
    assert.equal(shelf.kind, 'subscriptions');
    const opened = await s.call('POST', '/api/launch', { body: { id: APP, recommendationId: shelf.items[0].id, toast: 'Search for it in YouTube' } });
    assert.equal(opened.json.returnValue, true);
    const launches = events().filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params);
    assert.deepEqual(launches, [{ id: APP, params: { contentTarget: 'v=previewvid0' } }]);
    assert.equal(events().some((l) => l.uri === 'luna://com.webos.notification/createToast'), false, 'no fallback toast when video launched directly');
  } finally {
    await s.stop();
    rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});
