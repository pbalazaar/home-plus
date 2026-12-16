'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const { mockServer, quiet, freshRequire } = require('./helpers');

let server, tvmazeDown = false, cinemetaDown = false;
test.before(async () => {
  server = await mockServer((req, url) => {
    if (url.pathname === '/tvmaze/search/shows') {
      if (tvmazeDown) return { status: 500, json: {} };
      const q = url.searchParams.get('q');
      if (q === 'Stranger Things') return { json: [
        { show: { id: 1, name: 'Stranger Things', weight: 100, premiered: '2016-07-15', webChannel: { name: 'Netflix' }, externals: { imdb: 'tt4574334' } } },
        { show: { id: 2, name: 'Stranger Things', weight: 95, premiered: '2010-01-01', network: { name: 'Other' } } }
      ] };
      if (q === 'No Images Show') return { json: [
        { show: { id: 3, name: 'No Images Show', weight: 90, premiered: '2022-01-01', webChannel: { name: 'Netflix' }, externals: { imdb: 'tt9999999' } } }
      ] };
      if (q === 'Obscure Show') return { json: [
        { show: { id: 4, name: 'Obscure Show', weight: 15, premiered: '2020-01-01', network: { name: 'Local' } } }
      ] };
      if (q === 'Close Pair') return { json: [
        { show: { id: 5, name: 'Close Pair', weight: 88, premiered: '2020-01-01', network: { name: 'A' } } },
        { show: { id: 6, name: 'Close Pair', weight: 82, premiered: '2022-01-01', network: { name: 'B' } } }
      ] };
      if (q === 'Ambiguous') return { json: [
        { show: { id: 7, name: 'Ambiguous', weight: 85, premiered: '2020-01-01', network: { name: 'A' } } },
        { show: { id: 8, name: 'Ambiguous', weight: 80, premiered: '2024-01-01', network: { name: 'B' } } }
      ] };
      return { json: [] };
    }
    const imgs = /^\/tvmaze\/shows\/(\d+)\/images$/.exec(url.pathname);
    if (imgs) {
      if (imgs[1] === '1') return { json: [
        { type: 'poster', main: true, resolutions: { original: { url: 'https://static.tvmaze.com/poster.jpg', width: 1000, height: 1500 } } },
        { type: 'background', main: false, resolutions: { original: { url: 'https://static.tvmaze.com/small.jpg', width: 640, height: 360 } } },
        { type: 'background', main: false, resolutions: { original: { url: 'https://static.tvmaze.com/bg-hd.jpg', width: 1920, height: 1080 } } },
        { type: 'background', main: true, resolutions: { original: { url: 'https://static.tvmaze.com/bg-main.jpg', width: 1280, height: 720 } } }
      ] };
      return { json: [] };
    }
    const cm = /^\/cinemeta\/catalog\/(movie|series)\/top\/search=(.+)\.json$/.exec(url.pathname);
    if (cm) {
      if (cinemetaDown) return { status: 500, json: {} };
      const kind = cm[1], q = decodeURIComponent(cm[2]);
      if (kind === 'movie' && q === 'Glass Onion') return { json: { metas: [
        { id: 'tt11564570', name: 'Glass Onion', releaseInfo: '2022' }
      ] } };
      if (kind === 'movie' && q === 'Ambiguous') return { json: { metas: [
        { id: 'tt1111111', name: 'Ambiguous', releaseInfo: '2021' },
        { id: 'tt2222222', name: 'Ambiguous', releaseInfo: '1999' }
      ] } };
      if (kind === 'series' && q === 'Ambiguous') return { json: { metas: [
        { id: 'tt3333333', name: 'Ambiguous', releaseInfo: '2024' }
      ] } };
      return { json: { metas: [] } };
    }
    return { status: 404, json: {} };
  });
  process.env.HOMEPLUS_TVMAZE = `${server.base}/tvmaze`;
  process.env.HOMEPLUS_CINEMETA = `${server.base}/cinemeta`;
  process.env.HOMEPLUS_METAHUB = 'https://images.metahub.space';
});
test.after(() => server.close());
test.beforeEach(() => { tvmazeDown = cinemetaDown = false; });

function makeFallback() {
  return freshRequire('../service/artwork-fallback')({ log: quiet });
}

test('artwork-fallback: TVmaze resolves series by channel, strips localized season suffixes and prefers main HD background', async () => {
  const fb = makeFallback();
  assert.equal(await fb.find('Stranger Things - Stagione 4', 'Netflix'), 'https://static.tvmaze.com/bg-main.jpg');
  const hits = server.hits.length;
  assert.equal(await fb.find('Stranger Things: Staffel 2', 'Netflix'), 'https://static.tvmaze.com/bg-main.jpg');
  assert.equal(server.hits.length, hits, 'cached across season variants');
  assert.equal(await fb.find('No Images Show', 'Netflix'), 'https://images.metahub.space/background/large/tt9999999/img');
  assert.equal(await fb.find('Obscure Show', 'Netflix'), '');
  assert.equal(await fb.find('Close Pair', 'Netflix'), '');
});

test('artwork-fallback: Cinemeta resolves movies when TVmaze has no show, avoiding series collisions', async () => {
  const fb = makeFallback();
  assert.equal(await fb.find('Glass Onion', 'Netflix'), 'https://images.metahub.space/background/large/tt11564570/img');
  assert.equal(await fb.find('Ambiguous', 'Netflix'), '', 'skips movie when TVmaze already has ambiguous series with the same name');
  assert.equal(await fb.find('Ambiguous (1999)', 'Netflix'), 'https://images.metahub.space/background/large/tt2222222/img');
});

test('artwork-fallback: failed lookups retry after the short backoff', async (t) => {
  const fb = makeFallback();
  tvmazeDown = cinemetaDown = true;
  assert.equal(await fb.find('Glass Onion', 'Netflix'), '');
  tvmazeDown = cinemetaDown = false;
  const now = Date.now();
  t.mock.method(Date, 'now', () => now + 6 * 60 * 1000);
  assert.equal(await fb.find('Glass Onion', 'Netflix'), 'https://images.metahub.space/background/large/tt11564570/img');
});

test('artwork-fallback: cache is bounded with LRU eviction', async () => {
  process.env.HOMEPLUS_ARTWORK_CACHE_MAX = '2';
  try {
    const fb = makeFallback();
    const searches = () => server.hits.filter((h) => h.path === '/tvmaze/search/shows').length;
    const before = searches();
    await fb.find('Stranger Things', 'Netflix');
    await fb.find('No Images Show', 'Netflix');
    assert.equal(searches(), before + 2);
    // Touch Stranger Things so No Images Show becomes LRU
    await fb.find('Stranger Things', 'Netflix');
    assert.equal(searches(), before + 2, 'cached hit');
    // Third unique title evicts No Images Show
    await fb.find('Obscure Show', 'Netflix');
    assert.equal(searches(), before + 3);
    await fb.find('Stranger Things', 'Netflix');
    assert.equal(searches(), before + 3, 'recently touched title stays cached');
    await fb.find('No Images Show', 'Netflix');
    assert.equal(searches(), before + 4, 'LRU entry evicted and re-fetched');
  } finally {
    delete process.env.HOMEPLUS_ARTWORK_CACHE_MAX;
  }
});
