'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const createRecommendations = require('../service/recommendations');

test('provider recommendations keep title IDs private and launch the selected title', async () => {
  const calls = [];
  const lookups = [];
  const rows = [{ launchPointId: 'stan.webos2_default', contents: [
    { type: 'content', titleText: 'Crystal Lake', image: { url: 'https://example.com/card.jpg' },
      image_4k: { url: 'https://example.com/card-4k.jpg' },
      onClick: { targetAppId: 'stan.webos2', contentId: '186547' } },
    { type: 'content', titleText: 'Wrong app', onClick: { targetAppId: 'other.app', contentId: '1' } },
    { type: 'content', titleText: 'Crystal Lake', onClick: { targetAppId: 'stan.webos2', contentId: '186547' } }
  ] }];
  const luna = async (uri, params) => {
    calls.push({ uri, params });
    if (uri.endsWith('/getAllContents')) return { returnValue: true, allContents: rows };
    if (uri.endsWith('/getAppInfo')) return { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
    if (uri.endsWith('/launch')) return { returnValue: true };
    throw new Error(uri);
  };
  const recommendations = createRecommendations({ luna, tmdb: { detailsByTitle: async (title, provider) => {
    lookups.push([title, provider]);
    return { type: 'series', genre: 'Horror', year: 2026, rating: 7.4, overview: 'The story.', background: '', logo: '' };
  } }, log: () => {} });
  const shelf = await recommendations.featured('stan.webos2', 'Stan');
  assert.equal(shelf.kind, 'recommendations');
  assert.equal(shelf.items.length, 1);
  assert.equal(shelf.items[0].name, 'Crystal Lake');
  assert.deepEqual(lookups, [['Crystal Lake', 'Stan']]);
  assert.equal(shelf.items[0].genre, 'Horror');
  assert.equal(shelf.items[0].background, 'https://example.com/card-4k.jpg');
  assert.match(shelf.items[0].id, /^rec:[0-9a-f]{40}$/);
  assert.equal(JSON.stringify(shelf).includes('186547'), false, 'provider content IDs stay in the service');
  const plain = await recommendations.featured('stan.webos2', 'Stan', false);
  assert.equal(plain.items[0].overview, '', 'Details Off keeps recommendations without looking up TMDB');
  assert.deepEqual(lookups, [['Crystal Lake', 'Stan']]);
  assert.equal(calls.filter((c) => c.uri.endsWith('/getAllContents')).length, 1, 'hovering reuses recent rows');
  assert.equal((await recommendations.launch('stan.webos2', shelf.items[0].id)).returnValue, true);
  assert.deepEqual(calls[calls.length - 1], { uri: 'luna://com.webos.applicationManager/launch', params: {
    id: 'stan.webos2', replaceParams: { deeplinkingParams: { target: '$CONTENTID', value: '186547' } }
  } });
  for (const c of rows[0].contents) if (c.titleText === 'Crystal Lake') c.onClick.contentId = 'fresh-id';
  await recommendations.launch('stan.webos2', shelf.items[0].id);
  assert.equal(calls[calls.length - 1].params.replaceParams.deeplinkingParams.value, 'fresh-id', 'launch rereads expiring app links');
  assert.equal(await recommendations.launch('stan.webos2', 'rec:not-an-id'), null);
});

test('recommendations use only apps with a compatible title-link template', async () => {
  const luna = async (uri) => uri.endsWith('/getAllContents') ? { returnValue: true, allContents: [{
    launchPointId: 'youtube.leanback.v4_default', contents: [{ type: 'content', titleText: 'A video',
      onClick: { targetAppId: 'youtube.leanback.v4', contentId: 'v=abc' } }]
  }] } : { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"v=$CONTENTID"}' } };
  const recommendations = createRecommendations({ luna, tmdb: { detailsByTitle: async () => null }, log: () => {} });
  assert.equal(await recommendations.featured('youtube.leanback.v4'), null);
  assert.equal(await recommendations.launch('youtube.leanback.v4', 'rec:0000000000000000000000000000000000000000'), null);
});

test('duplicate title links open the app instead of a different namesake', async () => {
  const launches = [];
  const card = (id) => ({ type: 'content', titleText: 'Same Title', image: { url: 'https://example.com/' + id },
    onClick: { targetAppId: 'netflix', contentId: id } });
  const row = { launchPointId: 'netflix_default', contents: [card('A')] };
  const luna = async (uri, params) => {
    if (uri.endsWith('/getAllContents')) return { returnValue: true, allContents: [row] };
    if (uri.endsWith('/getAppInfo')) return { appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
    if (uri.endsWith('/launch')) { launches.push(params); return { returnValue: true }; }
    throw new Error(uri);
  };
  const recommendations = createRecommendations({ luna, tmdb: { detailsByTitle: async () => null }, log: () => {} });
  const selected = (await recommendations.featured('netflix', 'Netflix', false)).items[0];
  row.contents.push(card('B'));
  assert.equal(await recommendations.launch('netflix', selected.id), null, 'a newly ambiguous title cannot be verified');
  const ambiguous = (await recommendations.featured('netflix', 'Netflix', false)).items[0];
  assert.equal(ambiguous.background, 'https://example.com/A');
  row.contents.reverse();
  assert.equal(await recommendations.launch('netflix', ambiguous.id), null, 'reordering cannot change the selected title');
  row.contents = [card('B')];
  assert.equal(await recommendations.launch('netflix', ambiguous.id), null, 'an ambiguous displayed card stays app-only');
  assert.deepEqual(launches, []);
});

test('older webOS without recommendation methods leaves the TMDB fallback available', async () => {
  const calls = [];
  const luna = async (uri) => { calls.push(uri); return { returnValue: false, errorText: 'unknown method' }; };
  const recommendations = createRecommendations({ luna, tmdb: { detailsByTitle: async () => null }, log: () => {} });
  assert.equal(await recommendations.featured('netflix', 'Netflix'), null);
  assert.equal(await recommendations.featured('prime', 'Prime Video'), null);
  assert.equal(calls.filter((uri) => uri.endsWith('/getAllContents')).length, 1, 'unsupported method is not retried on each tile');
  assert.equal(await recommendations.launch('netflix', 'rec:0000000000000000000000000000000000000000'), null);
});

test('a private webOS method that never answers falls back promptly', async () => {
  const recommendations = createRecommendations({
    luna: () => new Promise(() => {}), tmdb: { detailsByTitle: async () => null }, log: () => {}
  });
  const started = Date.now();
  assert.equal(await recommendations.featured('netflix', 'Netflix'), null);
  assert.ok(Date.now() - started < 5000, 'the launcher can still ask TMDB for its popular shelf');
});

test('slow TMDB metadata does not hold an app recommendation shelf', async () => {
  const luna = async (uri) => uri.endsWith('/getAllContents') ? { returnValue: true, allContents: [{
    launchPointId: 'netflix_default', contents: [{ type: 'content', titleText: 'A title',
      onClick: { targetAppId: 'netflix', contentId: 'card-1' } }]
  }] } : { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  const recommendations = createRecommendations({
    luna, tmdb: { detailsByTitle: () => new Promise(() => {}) }, log: () => {}
  });
  const started = Date.now();
  const shelf = await recommendations.featured('netflix', 'Netflix');
  assert.equal(shelf.items[0].name, 'A title');
  assert.equal(shelf.items[0].overview, '');
  assert.ok(Date.now() - started < 5000, 'the app title remains available while TMDB is slow');
});

test('recommendations prefer image_4k or larger dimensions, and TMDB backdrops when available', async () => {
  const rows = [{ launchPointId: 'netflix_default', contents: [
    { type: 'content', titleText: 'Has 4K', image: { url: 'https://example.com/small.jpg' },
      image_4k: { url: 'https://example.com/large.jpg' }, onClick: { targetAppId: 'netflix', contentId: '1' } },
    { type: 'content', titleText: 'Only Standard', image: { url: 'https://example.com/only.jpg' },
      onClick: { targetAppId: 'netflix', contentId: '2' } },
    { type: 'content', titleText: 'Explicit Sizes', image: { url: 'https://example.com/big-image.jpg', width: 1280, height: 720 },
      image_4k: { url: 'https://example.com/small-4k.jpg', width: 480, height: 270 }, onClick: { targetAppId: 'netflix', contentId: '3' } },
    { type: 'content', titleText: 'TMDB Match', image: { url: 'https://example.com/small2.jpg' },
      image_4k: { url: 'https://example.com/4k2.jpg' }, onClick: { targetAppId: 'netflix', contentId: '4' } }
  ] }];
  const luna = async (uri) => uri.endsWith('/getAllContents') ? { returnValue: true, allContents: rows }
    : { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  const recommendations = createRecommendations({
    luna,
    tmdb: { detailsByTitle: async (title) => title === 'TMDB Match' ? { background: 'https://image.tmdb.org/t/p/w1280/match.jpg' } : null },
    log: () => {}
  });
  const shelf = await recommendations.featured('netflix', 'Netflix');
  assert.deepEqual(shelf.items.map((it) => it.background), [
    'https://example.com/large.jpg',
    'https://example.com/only.jpg',
    'https://example.com/big-image.jpg',
    'https://image.tmdb.org/t/p/w1280/match.jpg'
  ]);
});

test('Prime Video recommendations request a 1080p rendition of the same image', async () => {
  const cdn = 'https://images-eu.ssl-images-amazon.com/images/S/';
  const card = (titleText, url) => ({ type: 'content', titleText, image: { url },
    onClick: { targetAppId: 'amazon', contentId: titleText } });
  const rows = [{ launchPointId: 'amazon_default', contents: [
    card('Season artwork', cdn + 'pv-target-images/title._UR1920,1080_._QL65_._FMjpg_._UR480,270_.png'),
    card('Sports artwork', cdn + 'le-target-images-prod/BOXART-16X9/1920x1080._FMjpg_._UR480,270_.jpg'),
    card('Unrecognized rendition', cdn + 'pv-target-images/title._UR480,360_.png'),
    card('Other CDN', 'https://example.com/images/S/pv-target-images/title._UR480,270_.jpg'),
    card('TMDB Match', cdn + 'pv-target-images/title._FMjpg_._UR480,270_.jpg')
  ] }];
  const luna = async (uri) => uri.endsWith('/getAllContents') ? { returnValue: true, allContents: rows }
    : { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  const tmdbArt = 'https://image.tmdb.org/t/p/w1280/match.jpg';
  const recommendations = createRecommendations({ luna,
    tmdb: { detailsByTitle: async (title) => title === 'TMDB Match' ? { background: tmdbArt } : null }, log: () => {} });
  const shelf = await recommendations.featured('amazon', 'Prime Video');
  assert.deepEqual(shelf.items.map((it) => [it.background, it.backgroundFallback || '']), [
    [cdn + 'pv-target-images/title._UR1920,1080_._QL65_._FMjpg_._UR1920,1080_.png', rows[0].contents[0].image.url],
    [cdn + 'le-target-images-prod/BOXART-16X9/1920x1080._FMjpg_._UR1920,1080_.jpg', rows[0].contents[1].image.url],
    [rows[0].contents[2].image.url, ''],
    [rows[0].contents[3].image.url, ''],
    [tmdbArt, '']
  ]);
});

async function recommendationArtwork(appId, title, pictures, thumbnails = []) {
  const luna = async (uri) => uri.endsWith('/getAllContents') ? { returnValue: true, allContents: [{
    launchPointId: `${appId}_default`, contents: pictures.map((url, i) => ({
      type: 'content', titleText: `Title ${i}`, image_4k: { url }, image: { url: thumbnails[i] },
      onClick: { targetAppId: appId, contentId: String(i) }
    }))
  }] } : { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  const recommendations = createRecommendations({ luna, tmdb: { detailsByTitle: async () => null }, log: () => {} });
  const shelf = await recommendations.featured(appId, title);
  return shelf.items.map((it) => [it.background, it.backgroundFallback || '']);
}

test('Joyn recommendations request a 1080p rendition from LG’s image service', async () => {
  const cdn = 'http://eic.imagesvc.lgtvcommon.com/homeprv/';
  const image = cdn + 'joyn/DE/1/title.JPEG?h=540';
  const alreadyLarge = cdn + 'joyn/DE/1/other.JPEG?h=2160';
  const anotherApp = cdn + 'other/DE/1/title.JPEG?h=540';
  const original = 'https://img.joyn.de/ingest/t_001/title.jpg/profile:nextgen-iosphone-livestill-503x283';
  assert.deepEqual(await recommendationArtwork('joyn', 'Joyn', [image, alreadyLarge, anotherApp, original]), [
    [cdn + 'joyn/DE/1/title.JPEG?h=1080', image],
    [alreadyLarge, ''], [anotherApp, ''], [original, '']
  ]);
});

test('Joyn prefers the sharper rendition of the same artwork from Joyn’s own CDN', async () => {
  const lg = 'http://eic.imagesvc.lgtvcommon.com/homeprv/joyn/DE/1/title.JPEG?h=540';
  const prefix = 'https://img.joyn.de/ingest/t_001/title.jpg/';
  const thumbnail = prefix + 'profile:nextgen-iosphone-livestill-503x283';
  const larger = prefix + 'profile:nextgen-web-primarycut-1920x1080';
  const otherHost = thumbnail.replace('img.joyn.de', 'example.com');
  assert.deepEqual(await recommendationArtwork('joyn', 'Joyn', [lg, '', lg], [thumbnail, thumbnail, otherHost]), [
    [larger, lg], [larger, thumbnail], [lg.replace('h=540', 'h=1080'), lg]
  ]);
});

test('Disney+ recommendations request full-HD artwork and keep composition parameters', async () => {
  const cdn = 'https://disney.images.edge.bamgrid.com/ripcut-delivery/v1/disney/disco/general/';
  const still = cdn + 'title/scale?width=960';
  const composite = cdn + 'title/compose?label=Season%20Premiere&width=960';
  const ambiguous = cdn + 'title/scale?width=960&width=444';
  const alreadyLarge = cdn + 'title/scale?width=3840';
  const unknown = 'https://example.com/art/scale?width=960';
  assert.deepEqual(await recommendationArtwork('com.disney.disneyplus-prod', 'Disney+', [still, composite, ambiguous, alreadyLarge, unknown]), [
    [cdn + 'title/scale?width=1920', still],
    [cdn + 'title/compose?label=Season%20Premiere&width=1920', composite],
    [ambiguous, ''], [alreadyLarge, ''], [unknown, '']
  ]);
});

test('Apple TV recommendations request 1080p artwork from mzstatic', async () => {
  const cdn = 'https://is1-ssl.mzstatic.com/image/thumb/vQE4XAK11RavRZXluNfj2g/';
  const half = cdn + '960x540.jpg';
  const thumb = cdn + '444x250.jpg';
  const full = cdn + '1920x1080.jpg';
  const poster = cdn + '600x900.jpg';
  const other = 'https://example.com/image/thumb/abc/960x540.jpg';
  assert.deepEqual(await recommendationArtwork('com.apple.appletv', 'Apple TV', [half, thumb, full, poster, other]), [
    [full, half], [full, thumb], [full, ''], [poster, ''], [other, '']
  ]);
});

test('YouTube recommendations request maxresdefault and fall back to LG’s artwork', async () => {
  const lg = 'http://eic.imagesvc.lgtvcommon.com/homeprv/youtube.leanback.v4/IT/1/vid.JPEG?h=540';
  const yt = 'https://i.ytimg.com/vi/soLurfPEZGY/hqdefault.jpg?sqp=-oaymwEX';
  const maxres = 'https://i.ytimg.com/vi/soLurfPEZGY/maxresdefault.jpg';
  assert.deepEqual(await recommendationArtwork('youtube.leanback.v4', 'YouTube', [lg, '', lg], [yt, yt, '']), [
    [maxres, lg], [maxres, yt], [lg.replace('h=540', 'h=1080'), lg]
  ]);
});

test('other apps using LG’s image service request 1080p for their own path only', async () => {
  const cdn = 'http://eic.imagesvc.lgtvcommon.com/homeprv/';
  const own = cdn + 'stan.webos2/AU/1/title.JPEG?h=540';
  const other = cdn + 'netflix/AU/1/title.JPEG?h=540';
  assert.deepEqual(await recommendationArtwork('stan.webos2', 'Stan', [own, other]), [
    [cdn + 'stan.webos2/AU/1/title.JPEG?h=1080', own],
    [other, '']
  ]);
});

test('Prime Video catalog metadata supplies clean titles and movie or season-1 release years to TMDB', async () => {
  const lookups = [];
  const rows = [{ launchPointId: 'amazon_default', contents: [
    { type: 'content', titleText: 'Reacher - Season 4', catalog: { title: 'Reacher', season_number: 4, release_year: 2026 },
      onClick: { targetAppId: 'amazon', contentId: '1' } },
    { type: 'content', titleText: 'The Terminal List - Season 1', catalog: { title: 'The Terminal List', season_number: 1, release_year: 2022 },
      onClick: { targetAppId: 'amazon', contentId: '2' } },
    { type: 'content', titleText: 'Stargate', catalog: { release_year: 1994 },
      onClick: { targetAppId: 'amazon', contentId: '3' } }
  ] }];
  const luna = async (uri) => uri.endsWith('/getAllContents') ? { returnValue: true, allContents: rows }
    : { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  const recommendations = createRecommendations({
    luna,
    tmdb: { detailsByTitle: async (...args) => { lookups.push(args); return null; } },
    log: () => {}
  });
  await recommendations.featured('amazon', 'Prime Video');
  assert.deepEqual(lookups, [
    ['Reacher', 'Prime Video'],
    ['The Terminal List', 'Prime Video', 2022],
    ['Stargate', 'Prime Video', 1994]
  ]);
});

test('small thumbnails without TMDB or CDN upgrades use the keyless artwork fallback', async () => {
  const calls = [];
  const rows = [{ launchPointId: 'netflix_default', contents: [
    { type: 'content', titleText: 'Small Thumb', image: { url: 'https://example.com/thumb.jpg', width: 380, height: 215 },
      onClick: { targetAppId: 'netflix', contentId: '1' } },
    { type: 'content', titleText: 'Already HD', image: { url: 'https://example.com/hd.jpg', width: 1280, height: 720 },
      onClick: { targetAppId: 'netflix', contentId: '2' } },
    { type: 'content', titleText: 'TMDB Matched', image: { url: 'https://example.com/thumb2.jpg', width: 380, height: 215 },
      onClick: { targetAppId: 'netflix', contentId: '3' } }
  ] }];
  const luna = async (uri) => uri.endsWith('/getAllContents') ? { returnValue: true, allContents: rows }
    : { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  const recommendations = createRecommendations({
    luna,
    tmdb: { detailsByTitle: async (t) => t === 'TMDB Matched' ? { background: 'https://image.tmdb.org/t/p/w1280/t.jpg' } : null },
    artworkFallback: { find: async (title, provider) => { calls.push([title, provider]); return 'https://static.tvmaze.com/hd.jpg'; } },
    log: () => {}
  });
  const shelf = await recommendations.featured('netflix', 'Netflix');
  assert.deepEqual(calls, [['Small Thumb', 'Netflix']]);
  assert.deepEqual(shelf.items.map((it) => [it.background, it.backgroundFallback || '']), [
    ['https://static.tvmaze.com/hd.jpg', 'https://example.com/thumb.jpg'],
    ['https://example.com/hd.jpg', ''],
    ['https://image.tmdb.org/t/p/w1280/t.jpg', '']
  ]);
  const off = await recommendations.featured('netflix', 'Netflix', false);
  assert.deepEqual(calls, [['Small Thumb', 'Netflix']], 'Details Off skips external fallback lookups');
  assert.equal(off.items[0].background, 'https://example.com/thumb.jpg');
});
