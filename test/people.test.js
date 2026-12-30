/* Family profiles: the people who share the TV, each with their own sign-ins and Continue Watching. Someone switches while
 * lists, renewals and sign-ins of the one before are still on their way: none of it may end up another's. Stremio and Trakt
 * here are one server, which knows each account by its key and can hold an answer back. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const { mockServer, sleep, until, startService } = require('./helpers');
const { gate } = require('./held');

const skip = process.platform === 'win32';
const film = (id, name) => ({ _id: id, type: 'movie', name, removed: false,
  state: { timeOffset: 600000, duration: 3000000, video_id: '', lastWatched: '2026-10-20T10:00:00Z' } });
const LIBRARY = { a: [film('tt0000001', 'Anna\'s film')], b: [film('tt0000002', 'Bea\'s film')], c: [film('tt0000003', 'Carlo\'s film')] };
const names = (r) => r.json.items.map((it) => it.name);

function phone(url, form) {
  return new Promise((resolve, reject) => {
    const body = form ? new URLSearchParams(form).toString() : '';
    const req = http.request(url, { method: form ? 'POST' : 'GET', headers: form ? { 'Content-Type': 'application/x-www-form-urlencoded', 'Content-Length': Buffer.byteLength(body) } : {} }, (res) => {
      let buf = '';
      res.on('data', (c) => { buf += c; });
      res.on('end', () => resolve(buf));
    });
    req.on('error', reject);
    req.end(body || undefined);
  });
}

/* A service with this config, and a server that answers Stremio's and Trakt's calls */
async function household(config, before = () => undefined, more = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-people-'));
  fs.mkdirSync(path.join(dir, 'config'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  const file = path.join(dir, 'config', 'config.json');
  fs.writeFileSync(file, JSON.stringify(Object.assign({ homeAsked: true }, config)));
  const server = await mockServer(async (req, url, body) => {
    const o = body ? JSON.parse(body) : {};
    const said = await before(url.pathname, o);
    if (said) return said;
    if (url.pathname.endsWith('datastoreGet')) return LIBRARY[o.authKey] ? { json: { result: LIBRARY[o.authKey] } } : { json: { error: { code: 1, message: 'no session' } } };
    if (url.pathname.startsWith('/sync/')) return { json: [] };
    return { json: { result: { success: true } } };
  });
  const env = { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1', HOMEPLUS_PREVIEW_HTTPS: server.base, HOMEPLUS_LISTS_WRITE_MS: '50', HOMEPLUS_KEYS_HOST: '127.0.0.1', ...more };
  const h = {
    dir, server, svc: await startService(dir, env),
    config: () => JSON.parse(fs.readFileSync(file, 'utf8')),
    get: (p) => h.svc.call('GET', p),
    post: (p, body) => h.svc.call('POST', p, { body: body || {} }),
    use: (id) => h.post('/api/people', { use: id }),
    has: (name) => fs.existsSync(path.join(dir, 'config', name)),
    async again() { await h.svc.stop(); h.svc = await startService(dir, env); },
    async done() {
      await h.svc.stop();
      await server.close();
      fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
    }
  };
  return h;
}

const TWO = { stremioAuthKey: 'a', people: { now: '1', last: 2, list: [{ id: '1', name: 'Anna', color: 0 }, { id: '2', name: 'Bea', color: 1, own: { stremioAuthKey: 'b' } }] } };

test('people: someone is added on a phone, starts with the household\'s Stremio and Home+ as it is, and signing them out leaves it to the other', { skip }, async () => {
  const h = await household({ stremioAuthKey: 'a', stremioEmail: 'us@example.com', plex: { token: 'p' }, layout: { order: ['netflix'], hidden: [] } });
  try {
    assert.deepEqual((await h.get('/api/accounts')).json.people, { now: '1', list: [] }, 'one person, as before');
    const open = (await h.post('/api/keys/open', { for: 'person' })).json;
    let page = await phone(open.url);
    assert.match(page, /name="mine"/);
    assert.match(page, /name="name"/);
    page = await phone(open.url, { mine: 'Anna', name: ' ' });
    assert.match(page, /Type a name first/);
    assert.match(page, /value="Anna"/, 'what was typed stays');
    assert.equal(h.config().people, undefined);
    const news = h.get('/api/events');
    await sleep(50);
    page = await phone(open.url, { mine: 'Anna', name: '<Bea>' });
    assert.match(page, /It’s on your TV now/);
    assert.ok((await news).json.events.includes('people'), 'the launcher is told');
    const now = (await h.get('/api/accounts')).json;
    assert.deepEqual(now.people, { now: '2', list: [{ id: '1', name: 'Anna', color: 0 }, { id: '2', name: '<Bea>', color: 1 }] });
    assert.deepEqual([now.stremio.connected, now.plex.connected], [true, false], 'Stremio is the household\'s, Plex is Anna\'s');
    const c = h.config();
    assert.deepEqual([c.stremioAuthKey, c.plex, c.people.list[0].own], ['a', undefined, { stremioAuthKey: 'a', stremioEmail: 'us@example.com', plex: { token: 'p' }, layout: { order: ['netflix'], hidden: [] } }]);
    assert.deepEqual(c.layout, { order: ['netflix'], hidden: [] }, 'the apps are as they were');

    const again = (await h.post('/api/keys/open', { for: 'person', id: '2' })).json;
    page = await phone(again.url);
    assert.match(page, /value="&lt;Bea&gt;"/, 'her name, to change');
    assert.doesNotMatch(page, /name="mine"/);
    await phone(again.url, { name: 'Bea' });
    assert.equal(h.config().people.list[1].name, 'Bea');

    await h.post('/api/stremio/disconnect');
    assert.ok(!h.server.hits.some((q) => /logout/i.test(q.path)), 'Anna still uses that sign-in: Stremio isn\'t told it\'s over');
    assert.equal((await h.use('1')).json.stremio.connected, true, 'and hers works');
    await h.post('/api/stremio/disconnect');
    assert.ok(h.server.hits.some((q) => /logout/i.test(q.path)), 'the last one with it: it is');
  } finally {
    await h.done();
  }
});

test('people: a switch gives the other\'s last list at once, and an answer for the one before stays theirs', { skip }, async () => {
  let hold = null;
  const h = await household(TWO, (p, o) => (hold && o.authKey === hold.key ? hold.at(p) : undefined));
  try {
    assert.deepEqual(names(await h.get('/api/continue')), ['Anna\'s film']);
    assert.deepEqual((await h.use('2')).json.people.now, '2');
    const hers = await h.get('/api/continue');
    assert.deepEqual(names(hers), ['Bea\'s film']);
    await until(() => h.has('top-shelf') && h.has('top-shelf-2'), 3000, 'a file each');
    await h.again();

    /* the TV has just come on, and Stremio is slow for both */
    hold = Object.assign(gate('/api/datastoreGet'), { key: 'b' });
    assert.deepEqual(names(await h.get('/api/continue')), ['Bea\'s film'], 'last time\'s, for whoever was in use');
    await hold.reached;
    await h.use('1');
    assert.deepEqual(names(await h.get('/api/continue')), ['Anna\'s film'], 'and hers as soon as she is');
    hold.open();
    await sleep(150);
    assert.deepEqual(names(await h.get('/api/continue')), ['Anna\'s film'], 'Bea\'s late answer isn\'t Anna\'s');

    /* asked for by one, answered once the other is in use */
    fs.rmSync(path.join(h.dir, 'config', 'top-shelf-2'));
    await h.again();
    await h.use('2');
    hold = Object.assign(gate('/api/datastoreGet'), { key: 'b' });
    await h.post('/api/stremio/disconnect');
    const c = h.config();
    c.stremioAuthKey = 'b';
    fs.writeFileSync(path.join(h.dir, 'config', 'config.json'), JSON.stringify(c));
    const late = h.get('/api/continue');
    await hold.reached;
    await h.use('1');
    hold.open();
    await late; /* (the launcher drops it: it asked for someone else, S.people.turn) */
    assert.deepEqual(names(await h.get('/api/continue')), ['Anna\'s film']);
  } finally {
    await h.done();
  }
});

test('people: Trakt\'s new tokens go to whoever\'s they are, however late', { skip }, async () => {
  const hold = gate('/oauth/token');
  const h = await household({ traktClientId: 'id', traktAccess: 'old', traktRefresh: 'anna-1', traktExpires: 1000, people: TWO.people }, async (p, o) => {
    await hold.at(p);
    if (p === '/oauth/token') return { json: { access_token: 'new', refresh_token: `${o.refresh_token}-next`, expires_in: 86400, created_at: Math.floor(Date.now() / 1000) } };
    return undefined;
  });
  try {
    const asked = h.get('/api/continue');
    await hold.reached;
    await h.use('2');
    hold.open();
    await asked;
    await until(() => (h.config().people.list[0].own || {}).traktRefresh === 'anna-1-next', 3000, 'Anna\'s new tokens');
    const c = h.config();
    assert.deepEqual([c.traktAccess, c.traktRefresh], [undefined, undefined], 'Bea has no Trakt');
    assert.equal((await h.use('1')).json.trakt.connected, true);
    assert.equal(h.config().traktRefresh, 'anna-1-next');
  } finally {
    await h.done();
  }
});

test('people: another colour, removed with their sign-ins and lists, and what can\'t be is refused', { skip }, async () => {
  const h = await household(TWO);
  try {
    assert.equal((await h.post('/api/people', { id: '2', color: 4 })).json.people.list[1].color, 4);
    for (const body of [{ use: '9' }, { remove: '9' }, { id: '2', color: 40 }]) assert.notEqual((await h.post('/api/people', body)).status, 200, JSON.stringify(body));
    await h.use('2');
    await h.get('/api/continue');
    await until(() => h.has('top-shelf-2'), 3000, 'Bea\'s list on disk');
    const left = (await h.post('/api/people', { remove: '2' })).json;
    assert.deepEqual([left.people.now, left.people.list.length], ['1', 1], 'the other is in use');
    assert.ok(!JSON.stringify(h.config()).includes('"b"') && !h.has('top-shelf-2'), 'nothing of hers is left');
    assert.deepEqual(names(await h.get('/api/continue')), ['Anna\'s film']);
    assert.notEqual((await h.post('/api/people', { remove: '1' })).status, 200, 'the last one stays');
  } finally {
    await h.done();
  }
});

test('people: switches, lists and slow answers in random order: no title ever under another\'s name', { skip }, async () => {
  let seed = 11;
  const random = (n) => { seed = (seed * 1103515245 + 12345) % 2147483648; return Math.floor(seed / 65536) % n; };
  const people = { now: '1', last: 3, list: [{ id: '1', name: 'Anna' }, { id: '2', name: 'Bea', own: { stremioAuthKey: 'b' } }, { id: '3', name: 'Carlo', own: { stremioAuthKey: 'c' } }] };
  const h = await household({ stremioAuthKey: 'a', people }, async (p) => { if (p.endsWith('datastoreGet')) await sleep(random(12)); });
  const film = { 1: 'Anna\'s film', 2: 'Bea\'s film', 3: 'Carlo\'s film' };
  const asked = [], turns = ['1'];
  try {
    let now = '1';
    for (let i = 0; i < 250; i++) {
      const what = random(4);
      if (what === 0) { now = String(1 + random(3)); turns.push(now); await h.use(now); }
      else if (what === 1) await sleep(random(8));
      else { /* whoever's in use from its question to its answer: the launcher takes it only if that's one person */
        const from = turns.length - 1;
        asked.push(h.get('/api/continue').then((r) => { for (const n of names(r)) assert.ok(turns.slice(from).some((id) => film[id] === n), n); }));
      }
    }
    await Promise.all(asked);
    assert.deepEqual(names(await h.get('/api/continue')), [film[now]]);
    for (const id of ['1', '2', '3']) {
      await h.use(id);
      assert.deepEqual(names(await h.get('/api/continue')), [film[id]]);
      assert.equal(h.config().stremioAuthKey, { 1: 'a', 2: 'b', 3: 'c' }[id]);
    }
  } finally {
    await h.done();
  }
});

test('people: Home+ is as each has made it: apps, looks, Accessibility, Control Center, language, wallpaper', { skip }, async () => {
  const picture = (fill) => Buffer.concat([Buffer.from([0xff, 0xd8, 0xff, 0xc0, 0, 17, 8, 0x04, 0x38, 0x07, 0x80, 3, 1, 0x11, 0, 2, 0x11, 1, 3, 0x11, 1]), Buffer.alloc(64, fill), Buffer.from([0xff, 0xd9])]);
  const h = await household(TWO, undefined, { HOMEPLUS_PREVIEW_AUDIO_GUIDANCE: 'off', HOMEPLUS_LOCALES_DIR: path.join(__dirname, '../native/assets/locales') });
  const kept = (name) => path.join(h.dir, 'config', name);
  const all = async () => {
    const [prefs, layout, control, language, wall] = await Promise.all(['/api/prefs', '/api/layout', '/api/control', '/api/language', '/api/wallpaper'].map((p) => h.get(p)));
    return { look: prefs.json.iconLook, large: prefs.json.largeText, spoken: prefs.json.spoken, ask: prefs.json.chooseProfile, order: layout.json.order,
      controls: control.json.controls.map((c) => c.id), language: language.json.choice, wall: wall.json.path };
  };
  try {
    fs.writeFileSync(kept('wallpaper.jpg'), picture(1));
    await h.post('/api/prefs', { iconLook: 'clear', largeText: 2, spoken: true, chooseProfile: false });
    await h.post('/api/layout', { order: ['netflix'], hidden: ['youtube'] });
    await h.post('/api/control', { action: 'layout', controls: [{ id: 'power', size: 'small' }] });
    await h.post('/api/language', { language: 'it' });
    const anna = await all();
    assert.deepEqual([anna.look, anna.large, anna.spoken, anna.order, anna.language], ['clear', 2, true, ['netflix'], 'it']);
    assert.match(anna.wall, /^\/wallpaper\//);

    await h.use('2');
    await until(async () => (await all()).spoken === false, 3000, 'Bea had no spoken guidance: the TV\'s is off');
    const bea = await all();
    assert.deepEqual([bea.look, bea.large, bea.ask, bea.order, bea.language, bea.wall], [undefined, undefined, false, [], 'auto', ''], 'nothing of Anna\'s, but the TV\'s own');
    assert.ok(bea.controls.length > anna.controls.length, 'the controls Home+ comes with');
    fs.writeFileSync(kept('wallpaper-2.jpg'), picture(2));
    await h.post('/api/prefs', { iconLook: 'dark', chooseProfile: true });
    await h.post('/api/layout', { order: ['youtube'], hidden: [] });

    await h.use('1');
    await until(async () => (await all()).spoken === true, 3000, 'Anna\'s is on again');
    assert.deepEqual(await all(), Object.assign({}, anna, { ask: true }), 'all as she left it');

    /* someone new has it all as it is, and changes theirs alone */
    const open = (await h.post('/api/keys/open', { for: 'person' })).json;
    await phone(open.url, { name: 'Carlo' });
    assert.deepEqual(await all(), Object.assign({}, anna, { ask: true }));
    assert.ok(h.has('wallpaper-3.jpg'));
    await h.post('/api/wallpaper', { remove: true });
    await h.post('/api/prefs', { iconLook: 'tinted', spoken: false });
    await h.again();
    assert.deepEqual([(await all()).look, (await all()).wall], ['tinted', ''], 'and it\'s his after a restart');
    await h.use('1');
    await until(async () => (await all()).spoken === true, 3000, 'Anna\'s guidance');
    assert.deepEqual(await all(), Object.assign({}, anna, { ask: true }));
    await h.post('/api/people', { remove: '2' });
    assert.ok(!h.has('wallpaper-2.jpg') && h.has('wallpaper.jpg'), 'her picture goes with her');
  } finally {
    await h.done();
  }
});

test('people: a picture of their own comes with the name, and what isn\'t a small JPEG is refused', { skip }, async () => {
  const jpeg = (fill, side = 256) => Buffer.concat([Buffer.from([0xff, 0xd8, 0xff, 0xc0, 0, 17, 8, side >> 8, side & 255, side >> 8, side & 255, 3, 1, 0x11, 0, 2, 0x11, 1, 3, 0x11, 1]), Buffer.alloc(20000, fill), Buffer.from([0xff, 0xd9])]);
  const h = await household({ stremioAuthKey: 'a' });
  const list = async () => (await h.get('/api/accounts')).json.people.list;
  const picture = (id, version) => h.svc.call('GET', `/face/${id}/${version}`);
  const text = (b) => b.toString('base64');
  try {
    let open = (await h.post('/api/keys/open', { for: 'person' })).json;
    let page = await phone(open.url);
    assert.match(page, /name="minePicture"[\s\S]*name="picture"/);
    for (const [bad, why] of [[text(Buffer.from('GIF89a')), /JPEG/], ['%%%', /JPEG/], [text(jpeg(1, 300)), /too large/], [text(Buffer.concat([jpeg(1), Buffer.alloc(200000)])), /too large/], ['A'.repeat(400000), /too large/]]) {
      page = await phone(open.url, { mine: 'Anna', name: 'Bea', picture: bad });
      assert.match(page, why);
      assert.equal(h.config().people, undefined, 'and nobody is added');
    }
    page = await phone(open.url, { mine: 'Anna', minePicture: text(jpeg(1)), name: 'Bea', picture: '' });
    assert.match(page, /It’s on your TV now/);
    let [anna, bea] = await list();
    assert.match(anna.picture, /^[0-9a-f]{16}$/);
    assert.deepEqual([bea.name, bea.picture], ['Bea', undefined]);
    assert.equal((await picture(1, anna.picture)).status, 200);
    for (const at of ['1/0000000000000000', `2/${anna.picture}`, '1/', '1', `../config.json/${anna.picture}`, '..%2f1/x']) assert.equal((await h.svc.call('GET', `/face/${at}`)).status, 404, at);
    open = (await h.post('/api/keys/open', { for: 'person', stay: true })).json;
    await phone(open.url, { name: 'Carlo' });
    const three = (await h.get('/api/accounts')).json.people;
    assert.deepEqual([three.now, three.list.map((p) => p.name)], ['2', ['Anna', 'Bea', 'Carlo']], 'from the first setup: whoever is in use stays so');
    await h.post('/api/people', { remove: '3' });
    if (process.platform !== 'win32') assert.equal(fs.statSync(path.join(h.dir, 'config', 'face-1.jpg')).mode & 0o777, 0o600);

    const edit = async (form) => { open = (await h.post('/api/keys/open', { for: 'person', id: '1' })).json; return phone(open.url, form); };
    await edit({ name: 'Annie', picture: '' });
    assert.deepEqual((await list())[0], { id: '1', name: 'Annie', color: anna.color, picture: anna.picture }, 'no other picture chosen: hers stays');
    await edit({ name: 'Annie', picture: text(jpeg(2)) });
    const other = (await list())[0].picture;
    assert.notEqual(other, anna.picture);
    assert.equal((await picture(1, anna.picture)).status, 404);
    await h.again();
    assert.equal((await picture(1, other)).status, 200, 'after a restart too');
    assert.equal((await h.post('/api/people', { id: '1', picture: false })).json.people.list[0].picture, undefined);
    assert.ok(!h.has('face-1.jpg'));
    assert.notEqual((await h.post('/api/people', { id: '9', picture: false })).status, 200);
    await edit({ name: 'Annie', picture: text(jpeg(3)) });
    await h.post('/api/people', { remove: '1' });
    assert.ok(!h.has('face-1.jpg'), 'it goes with her');
  } finally { await h.done(); }
});

/* "Who's Watching?": the power state webOS gives, a wake 1.5 s and one 3 s after the start */
const wakes = (on) => ({ HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({ getPowerState: on }) });
const WAKE = wakes([[0, { state: 'Active' }], [1000, { state: 'Active Standby' }], [1500, { state: 'Active' }], [3000, { state: 'Active Standby' }], [3500, { state: 'Active' }]]);
const asks = async (h) => (await h.get('/api/accounts')).json.people.choose;

test('people: each time the TV comes on, who\'s watching is asked until it\'s answered', { skip }, async () => {
  const h = await household(TWO, undefined, WAKE);
  try {
    assert.equal(await asks(h), undefined, 'not as the service starts');
    let first;
    await until(async () => (first = await asks(h)));
    assert.equal((await h.post('/api/people', { chosen: first + 1 })).json.people.choose, first, 'an answer to a question nobody asked');
    assert.equal((await h.post('/api/people', { chosen: first })).json.people.choose, undefined, 'answered');
    let second;
    await until(async () => (second = await asks(h)));
    assert.ok(second > first, 'another number for the next');
    assert.equal((await h.post('/api/people', { chosen: first })).json.people.choose, second, 'a late answer to the one before leaves it');
    assert.equal((await h.use('2')).json.people.choose, undefined, 'somebody picked: that answers it');
  } finally { await h.done(); }
});

test('people: nobody is asked for alone, or with Choose Profile on Wake off', { skip }, async () => {
  const both = await Promise.all([household({ stremioAuthKey: 'a' }, undefined, WAKE), household(Object.assign({ prefs: { chooseProfile: false } }, TWO), undefined, WAKE)]);
  try {
    await sleep(2300);
    for (const h of both) assert.equal(await asks(h), undefined);
  } finally { for (const h of both) await h.done(); }
});

test('each action people.c handles is handed on to it', () => {
  const src = path.join(__dirname, '..', 'native', 'src');
  const read = (f) => fs.readFileSync(path.join(src, f), 'utf8');
  const actions = read('actions.c');
  const missing = [...read('people.c').matchAll(/case (ACT_\w+):/g)].map((m) => m[1]).filter((a) => !new RegExp(`case ${a}:`).test(actions));
  assert.deepEqual(missing, [], 'people.c handles these, but run_action() never hands them on');
});
