/* The Top Shelf's lists, kept from one start of the TV to the next (service/src/kept.c, shelf.c): given at once, asked for
 * again behind, and the launcher told of one that has changed. Stremio here is a server that can be held back, be given
 * another list, or fail. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { mockServer, sleep, until, startService } = require('./helpers');
const { gate } = require('./held');

const windows = process.platform === 'win32';
const film = (i, name) => ({ _id: `tt000000${i}`, type: 'movie', name, removed: false,
  state: { timeOffset: 600000, duration: 3000000, video_id: '', lastWatched: `2026-10-${20 - i}T10:00:00Z` } });

test('shelf: the last list is there at once at the next start, and the new one follows', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  let library = [film(0, 'The Long Orbit'), film(1, 'Northbound')], hold = null, broken = false, asked = 0;
  const stremio = await mockServer(async (req, url) => {
    if (!url.pathname.endsWith('datastoreGet')) return { json: { result: {} } };
    asked++;
    if (hold) await hold.at(url.pathname);
    return broken ? { status: 500, body: 'no' } : { json: { result: library } };
  });
  const file = path.join(d, 'config', 'top-shelf');
  const env = { HOMEPLUS_PREVIEW_HTTPS: stremio.base, HOMEPLUS_LISTS_WRITE_MS: '100' };
  const kept = () => { try { return fs.readFileSync(file, 'utf8'); } catch (e) { return ''; } };
  const names = (r) => r.json.items.map((it) => it.name);
  let s = await startService(d, env);
  try {
    assert.deepEqual(names(await s.call('GET', '/api/continue')), ['The Long Orbit', 'Northbound'], 'the first time, it waits for Stremio');
    await until(() => kept().includes('Northbound'), 3000, 'the list on disk');
    assert.equal(fs.statSync(file).mode & 0o777, 0o600, 'for its owner alone');
    assert.ok(!kept().includes('/img/'), 'pictures at their own addresses');
    await s.stop();

    /* the next start: Stremio takes its time, and has another list by now */
    hold = gate('/api/datastoreGet');
    library = [film(0, 'Glass City'), film(1, 'The Long Orbit')];
    asked = 0;
    s = await startService(d, Object.assign({ HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' }, env));
    const first = await s.call('GET', '/api/continue');
    assert.deepEqual(names(first), ['The Long Orbit', 'Northbound'], 'last time\'s, with Stremio still to answer');
    assert.equal(first.json.connected, true, 'and who\'s signed in');
    await hold.reached; /* (asked behind it) */
    const news = s.call('GET', '/api/events');
    await sleep(50);
    assert.deepEqual(names(await s.call('GET', '/api/continue')), ['The Long Orbit', 'Northbound'], 'asked meanwhile, the same');
    assert.equal(asked, 1, 'for one question to Stremio');
    hold.open();
    assert.deepEqual((await news).json, { events: ['continue'] }, 'the launcher is told');
    assert.deepEqual(names(await s.call('GET', '/api/continue')), ['Glass City', 'The Long Orbit'], 'and has the new one');
    assert.equal(asked, 1, 'which needs no other question');
    await until(() => kept().includes('Glass City'), 3000, 'the new list on disk');
    await s.stop();

    /* the network isn't up yet as the TV starts */
    hold = null;
    broken = true;
    s = await startService(d, Object.assign({ HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' }, env));
    asked = 0;
    assert.deepEqual(names(await s.call('GET', '/api/continue')), ['Glass City', 'The Long Orbit'], 'nobody answers: last time\'s');
    await until(() => asked, 3000, 'Stremio to be asked');
    await sleep(100);
    assert.deepEqual(names(await s.call('GET', '/api/continue')), ['Glass City', 'The Long Orbit'], 'and it stays');

    /* signed out: gone, from the disk as well, and at once (the TV may be turned off next) */
    await s.stop();
    s = await startService(d, Object.assign({ HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' }, env, { HOMEPLUS_LISTS_WRITE_MS: '60000' }));
    assert.deepEqual(names(await s.call('GET', '/api/continue')), ['Glass City', 'The Long Orbit']);
    const out = await s.call('POST', '/api/stremio/disconnect', { body: {} });
    assert.equal(out.json.connected, false);
    await until(() => !fs.existsSync(file), 500, 'the lists to go from the disk');
    const after = await s.call('GET', '/api/continue');
    assert.deepEqual([after.json.stremio, names(after)], [false, []], 'signed out: not the list of the account before');
  } finally {
    await s.stop();
    stremio.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

/* A TV that was on before: the lists its servers gave then, and how it's started again (its config changed by change) */
async function before(d, apps, config, env, lists) {
  const dir = path.join(d, 'config'), file = path.join(dir, 'top-shelf');
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(d, 'apps.txt'), apps);
  fs.writeFileSync(path.join(dir, 'config.json'), JSON.stringify(Object.assign({ homeAsked: true }, config)));
  const all = Object.assign({ HOMEPLUS_PREVIEW_KEEP_CONFIG: '1', HOMEPLUS_LISTS_WRITE_MS: '50' }, env);
  const s = await startService(d, all);
  try {
    for (const [url, title] of lists) {
      await s.call('GET', url);
      await until(() => fs.existsSync(file) && fs.readFileSync(file, 'utf8').includes(title), 3000, `${title} on disk`);
    }
  } finally {
    await s.stop();
  }
  return (change, more) => {
    if (change) fs.writeFileSync(path.join(dir, 'config.json'), JSON.stringify(Object.assign({ homeAsked: true }, config, change)));
    return startService(d, Object.assign({}, all, more));
  };
}

const jellyfin = (base) => ({ jellyfin: { url: base, token: 'T1', userId: 'u1', user: 'Ann', name: 'Home' }, jellyfinDevice: 'dev1' });
const watching = { Items: [{ Id: 'i1', Type: 'Movie', Name: 'Glass City', RunTimeTicks: 60e9, UserData: { PlaybackPositionTicks: 6e9 } }] };

/* With no list from last time (someone has signed out since, or it was never whole), Continue Watching waits for Stremio, as the TV
 * starts for as long as its network takes. Settings -> Accounts doesn't. */
test('shelf: who\'s signed in is known at once, while the first list still waits for its server', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  fs.mkdirSync(path.join(d, 'config'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  fs.writeFileSync(path.join(d, 'config', 'config.json'),
    JSON.stringify(Object.assign({ homeAsked: true, stremioAuthKey: 'k', traktClientId: 'id', stremioOriginToken: 'f'.repeat(32) }, jellyfin('http://127.0.0.1:9'))));
  const hold = gate('/api/datastoreGet');
  const stremio = await mockServer(async (req, url) => {
    await hold.at(url.pathname);
    return { json: { result: url.pathname.endsWith('datastoreGet') ? [film(0, 'The Long Orbit')] : {} } };
  });
  const s = await startService(d, { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1', HOMEPLUS_PREVIEW_HTTPS: stremio.base });
  try {
    let list = null;
    const listed = s.call('GET', '/api/continue').then((r) => { list = r.json; });
    await hold.reached;
    const r = await s.call('GET', '/api/accounts');
    assert.equal(r.status, 200);
    assert.equal(list, null, 'Continue Watching has no answer yet');
    const on = Object.keys(r.json).filter((name) => r.json[name].connected || r.json[name].paired);
    assert.deepEqual(on.sort(), ['jellyfin', 'stremio', 'stremioOrigin']);
    assert.deepEqual([r.json.trakt.configured, r.json.youtube.configured, r.json.tmdb.configured], [true, false, false]);
    assert.equal((await s.call('GET', '/api/accounts', { auth: false })).status, 403, 'for the launcher alone');
    hold.open();
    await listed;
    assert.deepEqual([list.stremio, list.items.map((it) => it.name)], [true, ['The Long Orbit']], 'then the list, which says it too');
    for (const name of Object.keys(r.json).filter((n) => n !== 'stremio')) assert.deepEqual(list[name], r.json[name], name);
  } finally {
    hold.open();
    await s.stop();
    stremio.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('shelf: OK on a card plays its title while its server still sleeps', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  let asleep = false;
  const server = await mockServer(async (req, url) => {
    if (asleep) return { hang: true };
    if (url.pathname.endsWith('datastoreGet')) return { json: { result: [film(0, 'The Long Orbit')] } };
    return { json: /Resume/.test(url.pathname) ? watching : { Items: [] } };
  });
  const luna = path.join(d, 'luna.log');
  const again = await before(d, 'org.jellyfin.webos|Jellyfin', Object.assign({ stremioAuthKey: 'k' }, jellyfin(server.base)),
    { HOMEPLUS_PREVIEW_HTTPS: server.base, HOMEPLUS_PREVIEW_STREMIO_ORIGIN: '1', HOMEPLUS_PREVIEW_LUNA_LOG: luna, HOMEPLUS_PREVIEW_APP_VERSIONS: '{"tv.stremioorigin.app":"1.2.1"}' },
    [['/api/continue?source=jellyfin', 'Glass City'], ['/api/continue', 'The Long Orbit']]);
  asleep = true;
  const s = await again();
  try {
    for (const [source, app, id] of [['jellyfin', 'org.jellyfin.webos', 'i1'], ['stremio', 'tv.stremioorigin.app', 'tt0000000']]) {
      const asked = Date.now();
      const r = await s.call('POST', '/api/resume', { body: { app, source, id } });
      assert.equal(r.status, 200, `${source}: ${JSON.stringify(r.json)}`);
      assert.ok(Date.now() - asked < 2000, `${source}: at once, not when its server gives up (${Date.now() - asked} ms)`);
      await until(() => fs.readFileSync(luna, 'utf8').includes(`"id":"${app}"`), 2000, `${app} to be opened`);
    }
    assert.ok(fs.readFileSync(luna, 'utf8').includes('stremio:///detail/movie/tt0000000'), 'Stremio Origin on that title');
  } finally {
    await s.stop();
    server.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

/* After a power cut the TV is up minutes before the router, and nobody goes back to Home+ once it is */
test('shelf: the network is up late: each list is asked for again by itself, and the launcher hears of it', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  let up = true, late = false, tries = 0;
  const server = await mockServer(async (req, url) => {
    if (!up) { tries++; return { status: 503, body: 'no' }; }
    if (url.pathname.endsWith('datastoreGet')) return { json: { result: [film(0, late ? 'Northbound' : 'The Long Orbit')] } };
    if (!/Resume/.test(url.pathname)) return { json: { Items: [] } };
    return { json: late ? { Items: [Object.assign({}, watching.Items[0], { Name: 'Harbour Lights' })] } : watching };
  });
  const again = await before(d, 'org.jellyfin.webos|Jellyfin', Object.assign({ stremioAuthKey: 'k' }, jellyfin(server.base)),
    { HOMEPLUS_PREVIEW_HTTPS: server.base }, [['/api/continue?source=jellyfin', 'Glass City'], ['/api/continue', 'The Long Orbit']]);
  const s = await again(null, { HOMEPLUS_LISTS_RETRY_MS: '60', HOMEPLUS_LISTS_STARTING_MS: '1' }); /* (the start's two minutes are over) */
  const names = (r) => r.json.items.map((it) => it.name);
  try {
    late = true;
    for (const [url, last, next] of [['/api/continue?source=jellyfin', 'Glass City', 'Harbour Lights'], ['/api/continue', 'The Long Orbit', 'Northbound']]) {
      up = false;
      tries = 0;
      assert.deepEqual(names(await s.call('GET', url)), [last], 'last time\'s');
      let news = null;
      s.call('GET', '/api/events').then((r) => { news = r.json; }, () => {});
      await until(() => tries > 3, 3000, `${url} to be asked for again, and again`);
      assert.equal(news, null, 'which is no news while nobody answers');
      up = true;
      await until(() => news, 3000, `the launcher to be told of ${url}`);
      assert.deepEqual(news, { events: ['continue'] });
      assert.deepEqual(names(await s.call('GET', url)), [next]);
    }
  } finally {
    await s.stop();
    server.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('shelf: its server has signed the account out: its titles go from the screen', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  let out = false;
  const server = await mockServer(async (req, url) => (out ? { status: 401, json: {} } : { json: /Resume/.test(url.pathname) ? watching : { Items: [] } }));
  const again = await before(d, 'org.jellyfin.webos|Jellyfin', jellyfin(server.base), {}, [['/api/continue?source=jellyfin', 'Glass City']]);
  out = true;
  const s = await again();
  try {
    const news = s.call('GET', '/api/events');
    await sleep(50);
    assert.equal((await s.call('GET', '/api/continue?source=jellyfin')).json.items.length, 1, 'last time\'s, at once');
    assert.deepEqual((await news).json, { events: ['continue'] }, 'the launcher is told');
    const now = await s.call('GET', '/api/continue?source=jellyfin');
    assert.deepEqual([now.json.connected, now.json.items], [false, []]);
  } finally {
    await s.stop();
    server.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('shelf: another YouTube account, signed in with the same client, has its own list', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  const google = await mockServer(async (req, url) => {
    const who = req.headers.authorization === 'Bearer of-ann' ? 'Ann' : 'Bo';
    if (url.pathname.endsWith('/subscriptions')) return { json: { items: [{ snippet: { resourceId: { channelId: `UC${'c'.repeat(22)}` } } }] } };
    if (url.pathname.endsWith('/playlistItems')) return { json: { items: [{ contentDetails: { videoId: 'video_12345', videoPublishedAt: new Date(Date.now() - 7200e3).toISOString() } }] } };
    return { json: { items: [{ id: 'video_12345', contentDetails: { duration: 'PT14M12S' }, snippet: { title: `For ${who}`, channelTitle: 'c', description: '',
      liveBroadcastContent: 'none', thumbnails: { maxres: { url: 'https://i.ytimg.com/vi/x/maxresdefault.jpg' } } } }] } };
  });
  const account = (access, refresh) => ({ youtubeClientId: 'x.apps.googleusercontent.com', youtubeClientSecret: 's',
    youtubeAccess: access, youtubeRefresh: refresh, youtubeExpires: Date.now() + 3600e3 });
  const list = '/api/featured?app=youtube.leanback.v4';
  const again = await before(d, 'youtube.leanback.v4|YouTube', account('of-ann', 'r1'),
    { HOMEPLUS_GOOGLE_OAUTH: google.base, HOMEPLUS_YOUTUBE_API: `${google.base}/youtube/v3` }, [[list, 'For Ann']]);
  let s = await again(account('of-ann-renewed', 'r1'));
  try {
    assert.deepEqual((await s.call('GET', list)).json.items.map((it) => it.name), ['For Ann'], 'a renewed sign-in is the same account');
    await s.stop();
    s = await again(account('of-bo', 'r2'));
    assert.deepEqual((await s.call('GET', list)).json.items.map((it) => it.name), ['For Bo']);
  } finally {
    await s.stop();
    google.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('shelf: webOS too busy to say what an app publishes: its last list stays', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  const names = async (s) => (await s.call('GET', '/api/featured?app=netflix')).json.items.map((it) => it.name);
  const again = await before(d, 'netflix|Netflix', {}, { HOMEPLUS_PREVIEW_RECOMMENDATIONS: '1' }, [['/api/featured?app=netflix', 'Northern Lights']]);
  const s = await again(null, { HOMEPLUS_PREVIEW_LUNA_SLOW: 'getAllContents=4000' });
  try {
    const last = await names(s);
    assert.ok(last.includes('Northern Lights'));
    await sleep(2800); /* (it's waited for 2.5 s) */
    assert.deepEqual(await names(s), last);
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

/* The button beside the clock: every account's list as one (GET /api/watching). */
test('shelf: every account\'s titles are one list, last watched first, and a slow server doesn\'t hold it back', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shelf-'));
  fs.mkdirSync(path.join(d, 'config'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const file = path.join(d, 'config', 'config.json');
  const hold = gate('/UserItems/Resume');
  let asked = 0, down = false;
  const jf = (id, name, when) => ({ Id: id, Type: 'Movie', Name: name, RunTimeTicks: 60e9, UserData: { PlaybackPositionTicks: 6e9, LastPlayedDate: when } });
  const server = await mockServer(async (req, url) => {
    if (url.pathname.endsWith('datastoreGet')) return { json: { result: [film(0, 'The Long Orbit'), film(5, 'Northbound')] } };
    if (!/Resume|NextUp/.test(url.pathname)) return { json: { result: {} } };
    asked++;
    await hold.at(url.pathname);
    if (down) return { status: 500, body: 'no' };
    return { json: { Items: /Resume/.test(url.pathname) ? [jf('i1', 'Glass City', '2026-10-17T10:00:00.1234567Z'), jf('i2', 'Undated')] : [] } };
  });
  const env = { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1', HOMEPLUS_PREVIEW_HTTPS: server.base };
  const start = (config) => {
    fs.writeFileSync(file, JSON.stringify(Object.assign({ homeAsked: true }, config)));
    fs.rmSync(path.join(d, 'config', 'top-shelf'), { force: true });
    return startService(d, env);
  };
  const names = (r) => r.json.items.map((it) => it.name);
  let s = await start(Object.assign({ stremioAuthKey: 'k' }, jellyfin(server.base)));
  try {
    const at = Date.now();
    assert.deepEqual(names(await s.call('GET', '/api/watching')), ['The Long Orbit', 'Northbound'], 'Stremio\'s, with Jellyfin still to answer');
    assert.ok(Date.now() - at < 5000, 'after a moment');
    const news = s.call('GET', '/api/events');
    await sleep(50);
    hold.open();
    assert.deepEqual((await news).json, { events: ['continue'] }, 'the launcher is told once Jellyfin\'s are in');
    const r = await s.call('GET', '/api/watching');
    assert.deepEqual(names(r), ['The Long Orbit', 'Glass City', 'Northbound', 'Undated'], 'in the order they were watched, one without a date last');
    assert.deepEqual([r.json.connected, r.json.items.map((it) => it.source)], [true, ['stremio', 'jellyfin', 'stremio', 'jellyfin']]);
    assert.ok(r.json.items[0].picture.startsWith('/img/'), 'a picture through the service');
    assert.equal(r.json.items[0].background, undefined, 'and only what a card needs');
    assert.equal((await s.call('GET', '/api/watching', { auth: false })).status, 403, 'for the launcher alone');
    await s.stop();

    /* a server that can't be asked: the others' titles, and no event that would have the launcher ask again and again */
    down = true;
    s = await start(Object.assign({ stremioAuthKey: 'k' }, jellyfin(server.base)));
    assert.deepEqual(names(await s.call('GET', '/api/watching')), ['The Long Orbit', 'Northbound']);
    await s.stop();

    asked = 0;
    s = await start({});
    const none = await s.call('GET', '/api/watching');
    assert.deepEqual([none.json, asked], [{ person: '1', connected: false, items: [] }, 0], 'nobody signed in: at once, and nobody is asked');
  } finally {
    hold.open();
    await s.stop();
    server.close();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});
