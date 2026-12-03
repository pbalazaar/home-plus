// Runs the real Home+ service on this machine with a stubbed webOS runtime,
// fake apps and fake Stremio data, so the native front end can be previewed.
// usage: NODE_PATH=<dir with webos-service stub> node harness.js <assetsDir> <serviceDir>
'use strict';
const fs = require('fs');
const path = require('path');
const https = require('https');
const { URL } = require('url');
const { EventEmitter } = require('events');
const { png } = require('./png');

const [assets, serviceDir] = process.argv.slice(2);
const { mkdirSync } = require(path.join(serviceDir, 'mkdir'));
const { requestOptions } = require(path.join(serviceDir, 'net'));
const APPS = fs.readFileSync(path.join(assets, 'apps.txt'), 'utf8').trim().split(',').map((s) => s.split('|'));
/* YouTube, by the id it has on this list: the preview's is its real one (tests' lists may call it "youtube") */
const YOUTUBE = APPS.some(([id]) => id === 'youtube.leanback.v4') ? 'youtube.leanback.v4' : 'youtube';
const COLORS = { netflix: '#E50914', prime: '#00A8E1', disney: '#113CCF', hdmi1: '#3A3A40' };

// Stremio: a signed-in config and five shows mid-watch. The config lives in HOMEPLUS_CONFIG_DIR
// when it's set (tests, and run.sh, which need no root), else where the TV keeps it.
const CONFIG_DIR = process.env.HOMEPLUS_CONFIG_DIR || '/var/lib/homeplus';
const CONFIG_FILE = path.join(CONFIG_DIR, 'config.json');
const UPDATE_MODE = process.env.HOMEPLUS_PREVIEW_UPDATES || '';
let UPDATE_PACKAGE_DIR;
mkdirSync(CONFIG_DIR);
// A modeled newer TV for the default-Home scenes and API integration checks. No production switch.
const HOME_MODEL = process.env.HOMEPLUS_PREVIEW_DEFAULT_HOME;
const HOME_APP = 'com.github.pbalazaar.homeplus', STOCK_HOME = 'com.webos.app.home';
if (HOME_MODEL) {
  process.env.HOMEPLUS_APP_DIR = process.env.HOMEPLUS_APP_DIR || path.join(CONFIG_DIR, 'app');
  process.env.HOMEPLUS_DEFAULT_HOME_DIR = process.env.HOMEPLUS_DEFAULT_HOME_DIR || path.join(CONFIG_DIR, 'default-home');
  process.env.HOMEPLUS_INITD_DIR = process.env.HOMEPLUS_INITD_DIR || path.join(CONFIG_DIR, 'init.d');
  process.env.HOMEPLUS_RUNTIME_DIR = process.env.HOMEPLUS_RUNTIME_DIR || path.join(CONFIG_DIR, 'runtime');
  mkdirSync(process.env.HOMEPLUS_APP_DIR); mkdirSync(process.env.HOMEPLUS_RUNTIME_DIR);
  fs.writeFileSync(path.join(process.env.HOMEPLUS_APP_DIR, 'appinfo.json'), JSON.stringify({ id: HOME_APP, appCategory: ['home'] }));
  fs.writeFileSync(path.join(process.env.HOMEPLUS_APP_DIR, 'homeplus'), 'preview native app');
}
// HOMEPLUS_PREVIEW_FRESH: a first install (the welcome steps not done yet)
if (!process.env.HOMEPLUS_PREVIEW_KEEP_CONFIG || !fs.existsSync(CONFIG_FILE)) fs.writeFileSync(CONFIG_FILE, JSON.stringify(
  process.env.HOMEPLUS_PREVIEW_FRESH ? { stremioAuthKey: 'preview' } : { stremioAuthKey: 'preview', homeAsked: true, homeMode: 'watch' }));
// HOMEPLUS_PREVIEW_PREFS: launcher preferences to start with, as JSON
if (process.env.HOMEPLUS_PREVIEW_PREFS) {
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.prefs = JSON.parse(process.env.HOMEPLUS_PREVIEW_PREFS);
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}
// A packaged custom build for the preserved-update preview. The controller still
// verifies its real application/service inventory before trusting the fixed feed.
if (UPDATE_MODE === 'preserved' && process.env.HOMEPLUS_PREVIEW_UPDATE_REAL_WORKER !== '1') {
  const provenance = require(path.join(serviceDir, '..', 'tools', 'update-provenance'));
  const appDir = path.join(CONFIG_DIR, 'preserved-app');
  UPDATE_PACKAGE_DIR = path.join(CONFIG_DIR, 'preserved-package');
  process.env.HOMEPLUS_APP_DIR = appDir;
  mkdirSync(appDir); mkdirSync(UPDATE_PACKAGE_DIR);
  fs.writeFileSync(path.join(appDir, 'appinfo.json'), JSON.stringify({ id: HOME_APP, version: '0.26.0' }));
  fs.writeFileSync(path.join(appDir, 'homeplus'), 'preview custom native app');
  fs.writeFileSync(path.join(UPDATE_PACKAGE_DIR, 'packageinfo.json'), JSON.stringify({ id: HOME_APP, version: '0.26.0' }));
  const info = {
    schemaVersion: 1,
    upstream: { repository: 'pbalazaar/home-plus', version: '0.26.0', tag: 'v0.26.0', commit: 'a'.repeat(40) },
    source: { repository: 'preview/home-plus', commit: 'b'.repeat(40), base: 'c'.repeat(40), bases: ['c'.repeat(40)] },
    customised: true,
    customisations: ['native/src/updates.c'],
    updater: true
  };
  info.fileHashes = provenance.inventory(appDir, serviceDir, UPDATE_PACKAGE_DIR);
  fs.writeFileSync(path.join(appDir, 'update-info.json'), JSON.stringify(info));
}
// The service as it runs on the TV: elevated (root), whoever runs the preview.
// HOMEPLUS_PREVIEW_CC: a Control Center list to start with, as JSON ([{"id":...,"size":...}])
if (process.env.HOMEPLUS_PREVIEW_CC) {
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.controlCenter = JSON.parse(process.env.HOMEPLUS_PREVIEW_CC);
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}
// HOMEPLUS_PREVIEW_UNROOTED: as Homebrew Channel installs it, before elevation.
process.getuid = () => (process.env.HOMEPLUS_PREVIEW_UNROOTED ? 1000 : 0);
const SHOWS = ['Severed Signals', 'The Long Orbit', 'Northbound', 'Glass City', 'Midnight Kitchen'];
const ART = process.env.HOMEPLUS_PREVIEW_ART; // the titles' pictures from this server: <ART>/<i> (tests: the image proxy)
const library = SHOWS.map((name, i) => Object.assign({
  _id: `tt000000${i}`, type: i % 2 ? 'movie' : 'series', name, removed: false,
  state: { timeOffset: 600000 * (i + 2), duration: 3000000 + i * 900000, video_id: i % 2 ? '' : `tt000000${i}:${i + 1}:${i + 3}`,
    lastWatched: `2026-10-${20 - i}T10:00:00Z` }
}, ART ? { background: `${ART}/${i}` } : {}));

// HOMEPLUS_PREVIEW_HTTPS: Stremio's and Trakt's APIs (the service's https requests) are this server
// instead (tests: one that hangs up halfway through its replies)
const HTTPS = process.env.HOMEPLUS_PREVIEW_HTTPS;
// The service makes its requests as request(options, cb), which webOS 6's Node 8 needs: the URL is its parts
const target = (o) => `${o.protocol}//${o.hostname}${o.port ? `:${o.port}` : ''}${o.path}`;
https.request = (opts, cb) => {
  const url = target(opts);
  if (HTTPS) return require('http').request(Object.assign({}, opts, requestOptions(HTTPS + opts.path)), cb);
  const req = new EventEmitter();
  req.end = () => {
    const res = new EventEmitter();
    res.setEncoding = () => {};
    cb(res);
    res.emit('data', JSON.stringify({ result: String(url).endsWith('datastoreGet') ? library : {} }));
    res.emit('end');
  };
  req.destroy = () => {};
  return req;
};
// HOMEPLUS_PREVIEW_IMG_MS: pictures take this long to arrive (on the TV: ~250 ms)
const IMG_MS = Number(process.env.HOMEPLUS_PREVIEW_IMG_MS) || 0;
https.get = (opts, cb) => {
  const url = target(opts);
  const m = /tt000000(\d)/.exec(String(url));
  const res = fs.createReadStream(path.join(assets, `show${m ? m[1] : 0}.jpg`));
  res.statusCode = /\/logo\//.test(url) ? 404 : 200;
  res.headers = { 'content-type': 'image/jpeg' };
  setTimeout(() => cb(res), IMG_MS);
  return new EventEmitter();
};

// HOMEPLUS_PREVIEW_MEDIA: mock Jellyfin, Plex and Stremio sign-in servers (Jellyfin and Plex
// first in the dock). "signin": nobody is signed in, and each sign-in is approved on the
// second poll, as if the code was entered on a phone; anything else: already signed in.
if (process.env.HOMEPLUS_PREVIEW_MEDIA) {
  const http = require('http');
  const PORT = 47900, BASE = `http://127.0.0.1:${PORT}`;
  const signin = process.env.HOMEPLUS_PREVIEW_MEDIA === 'signin';
  const polls = { jellyfin: 0, plex: 0, stremio: 0 };
  const json = (res, code, o) => { res.writeHead(code, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(o)); };
  const image = (res, file, type) => { res.writeHead(200, { 'Content-Type': type }); fs.createReadStream(path.join(assets, file)).pipe(res); };
  const pick = (s) => [...String(s)].reduce((a, c) => a + c.charCodeAt(0), 0) % 5; // a stable picture per item
  const ticks = (min) => min * 600000000;
  const JF = [
    { Id: 'jf1', Type: 'Episode', Name: 'Signal Lost', SeriesName: 'Orbital', ParentIndexNumber: 1, IndexNumber: 4, RunTimeTicks: ticks(52),
      UserData: { PlaybackPositionTicks: ticks(19), LastPlayedDate: '2026-10-20T19:00:00Z' }, ImageTags: { Primary: 'p' }, BackdropImageTags: ['b'] },
    { Id: 'jf2', Type: 'Movie', Name: 'The Quiet Coast', RunTimeTicks: ticks(118), UserData: { PlaybackPositionTicks: ticks(64) },
      ImageTags: { Thumb: 't' }, BackdropImageTags: ['b'] },
    { Id: 'jf3', Type: 'Episode', Name: 'Tides', SeriesName: 'Harbor Lights', ParentIndexNumber: 2, IndexNumber: 1, RunTimeTicks: ticks(44),
      UserData: { PlaybackPositionTicks: 0 }, ImageTags: { Primary: 'p' }, BackdropImageTags: ['b'] }
  ];
  const PX = [
    { ratingKey: '101', type: 'episode', title: 'North Wind', grandparentTitle: 'Glass City', parentIndex: 3, index: 2, viewOffset: 1500000,
      duration: 2700000, thumb: '/library/metadata/101/thumb', art: '/library/metadata/100/art', lastViewedAt: 1760990000 },
    { ratingKey: '202', type: 'movie', title: 'Paper Planes', viewOffset: 3100000, duration: 6400000,
      thumb: '/library/metadata/202/thumb', art: '/library/metadata/202/art', lastViewedAt: 1760900000 }
  ];
  // Jellyfin's sessions: Home+ once it has registered, and the TV's app, whose playback is reported on a second
  // session it can't be sent commands on (as on the C3)
  const TV = { DeviceName: 'LG Smart TV', Client: 'Jellyfin Web', RemoteEndPoint: '127.0.0.1' };
  let jfHome = null, jfPlaying = null;
  const noContent = (res) => { res.writeHead(204); res.end(); };
  http.createServer((req, res) => {
    const u = new URL(req.url, BASE);
    const p = u.pathname;
    // Jellyfin
    if (p === '/QuickConnect/Initiate') return json(res, 200, { Code: '482913', Secret: 'jf-secret' });
    if (p === '/QuickConnect/Connect') return json(res, 200, { Authenticated: ++polls.jellyfin >= 2 });
    if (p === '/Users/AuthenticateWithQuickConnect') return json(res, 200, { AccessToken: 'jf-token', User: { Id: 'u1', Name: 'Paolo' }, ServerId: 's1' });
    if (p === '/UserItems/Resume') return json(res, 200, { Items: JF.slice(0, 2) });
    if (p === '/Shows/NextUp') return json(res, 200, { Items: JF.slice(2) });
    if (p === '/Sessions/Capabilities') {
      jfHome = { Id: 'home', DeviceName: 'LG TV', Client: 'Home+', RemoteEndPoint: '127.0.0.1', SupportsRemoteControl: false,
        DeviceId: (/DeviceId="([^"]*)"/.exec(req.headers.authorization) || [])[1] };
      return noContent(res);
    }
    if (p === '/Sessions') {
      return json(res, 200, [jfHome, Object.assign({ Id: 'tv', DeviceId: 'tv-1', SupportsRemoteControl: true }, TV),
        Object.assign({ Id: 'tv-playing', DeviceId: 'tv-2', SupportsRemoteControl: false, NowPlayingItem: jfPlaying }, TV)].filter(Boolean));
    }
    if (/^\/Sessions\/[^/]+\/Playing$/.test(p)) {
      jfPlaying = { Id: u.searchParams.get('itemIds') };
      return noContent(res);
    }
    if (/^\/Items\/[^/]+\/Images\//.test(p)) return image(res, `show${pick(p)}.jpg`, 'image/jpeg');
    // Plex: plex.tv, clients.plex.tv and the server, all here
    if (p === '/api/v2/pins' && req.method === 'POST') return json(res, 201, { id: 7, code: 'QGVR', qr: `${BASE}/qr-plex.png`, expiresIn: 900 });
    if (p === '/api/v2/pins/7') return json(res, 200, { authToken: ++polls.plex >= 2 ? 'plex-token' : null });
    if (p === '/api/v2/resources') {
      return json(res, 200, [{ name: 'Media Server', provides: 'server', owned: true, accessToken: 'plex-srv', connections: [{ uri: BASE, local: true }] }]);
    }
    if (p === '/api/v2/user') return json(res, 200, { username: 'paolo' });
    if (p === '/identity') return json(res, 200, { MediaContainer: {} });
    if (p === '/hubs/continueWatching') return json(res, 200, { MediaContainer: { Hub: [{ Metadata: PX }] } });
    if (p === '/photo/:/transcode') return image(res, `show${pick(u.searchParams.get('url'))}.jpg`, 'image/jpeg');
    // Stremio's TV sign-in
    if (p === '/api/v2/create') {
      return json(res, 200, { result: { success: true, code: 'VTIW', link: 'https://link.stremio.com/VTIW', qrcode: `${BASE}/qr.png` } });
    }
    if (p === '/api/v2/read') return json(res, 200, ++polls.stremio >= 2 ? { result: { authKey: 'preview' } } : { error: { code: 101, message: 'pending' } });
    if (p === '/qr.png') return image(res, 'qr.png', 'image/png');
    if (p === '/qr-plex.png') return image(res, 'qr-plex.png', 'image/png');
    json(res, 404, {});
  }).listen(PORT, '127.0.0.1');
  process.env.HOMEPLUS_PLEX_TV = process.env.HOMEPLUS_PLEX_CLIENTS = process.env.HOMEPLUS_STREMIO_LINK = BASE;
  process.env.HOMEPLUS_PREVIEW_ART = process.env.HOMEPLUS_PREVIEW_ART || BASE; // its pictures: the service refuses 127.0.0.1's otherwise
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.jellyfinServer = BASE; // no LAN broadcast in here: the server's address instead
  cfg.layout = { order: ['jellyfin', 'plex', 'stremio'], hidden: [] };
  if (signin) {
    delete cfg.stremioAuthKey;
  } else {
    cfg.jellyfin = { url: BASE, name: 'Living Room', userId: 'u1', user: 'Paolo', token: 'jf-token' };
    cfg.plex = { token: 'plex-token', user: 'paolo', url: BASE, server: 'Media Server', serverToken: 'plex-srv' };
  }
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}

// HOMEPLUS_PREVIEW_TMDB: a mock TMDB with three streaming services (Netflix, Prime Video,
// Disney+), their popular series and films, and logos for some titles.
if (process.env.HOMEPLUS_PREVIEW_TMDB) {
  const http = require('http');
  const PORT = 47901, BASE = `http://127.0.0.1:${PORT}`;
  const json = (res, o) => { res.writeHead(200, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(o)); };
  const image = (res, file, type) => setTimeout(() => {
    res.writeHead(200, { 'Content-Type': type });
    fs.createReadStream(path.join(assets, file)).pipe(res);
  }, IMG_MS);
  const PROVIDERS = [{ provider_id: 8, provider_name: 'Netflix' }, { provider_id: 9, provider_name: 'Amazon Prime Video' },
    { provider_id: 337, provider_name: 'Disney Plus' }, { provider_id: 2, provider_name: 'Apple TV' }];
  const NAMES = ['Northern Lights', 'The Long Orbit', 'Paper Moon', 'Severed Signals', 'Glass City', 'Midnight Kitchen', 'Harbor Lights'];
  const titles = (provider, kind) => NAMES.map((name, i) => ({ i, name })).filter(({ i }) => (i + provider) % 2 === (kind === 'tv' ? 0 : 1))
    .map(({ i, name }) => ({ id: provider * 100 + i, [kind === 'tv' ? 'name' : 'title']: name, popularity: 100 - i,
      [kind === 'tv' ? 'first_air_date' : 'release_date']: `${2020 + i}-05-01`, backdrop_path: `/b${(i + provider) % 5}.jpg`,
      vote_average: 8.4 - i / 10,
      genre_ids: [kind === 'tv' ? 18 : 12],
      overview: `${name} follows a small group whose plans change after an unexpected discovery. They must decide what matters most as the story unfolds.` }));
  http.createServer((req, res) => {
    const url = new URL(req.url, BASE), p = url.pathname;
    if (/^\/tmdb\/watch\/providers\//.test(p)) return json(res, { results: PROVIDERS });
    if (p === '/tmdb/search/multi') {
      const name = url.searchParams.get('query'), i = NAMES.indexOf(name);
      return json(res, { results: i < 0 ? [] : [{ id: 800 + i, media_type: 'tv', name, genre_ids: [18],
        first_air_date: '2025-01-01', vote_average: 8.4,
        overview: name + ' follows a small group whose plans change after an unexpected discovery.',
        backdrop_path: '/b' + i + '.jpg' }] });
    }
    if (/^\/tmdb\/tv\/80\d\/watch\/providers$/.exec(p))
      return json(res, { results: { US: { flatrate: [{ provider_id: 8 }] } } });
    if (p === '/tmdb/genre/tv/list') return json(res, { genres: [{ id: 18, name: 'Drama' }] });
    if (p === '/tmdb/genre/movie/list') return json(res, { genres: [{ id: 12, name: 'Adventure' }] });
    const found = /^\/tmdb\/find\/tt000000(\d)$/.exec(p);
    if (found) {
      const i = Number(found[1]), kind = i % 2 ? 'movie' : 'tv';
      const m = { genre_ids: [kind === 'tv' ? 18 : 12], vote_average: 8.3 - i / 10,
        overview: `${NAMES[i]} follows a small group whose plans change after an unexpected discovery. They must decide what matters most as the story unfolds.`,
        [kind === 'tv' ? 'first_air_date' : 'release_date']: `${2020 + i}-05-01` };
      return json(res, { movie_results: kind === 'movie' ? [m] : [], tv_results: kind === 'tv' ? [m] : [] });
    }
    const d = /^\/tmdb\/discover\/(tv|movie)$/.exec(p);
    if (d) return json(res, { results: titles(Number(new URL(req.url, BASE).searchParams.get('with_watch_providers')), d[1]) });
    if (p === '/tmdb/trending/all/day') {
      return json(res, { results: [...titles(7, 'tv'), ...titles(7, 'movie')].map((m) => Object.assign({ media_type: m.name ? 'tv' : 'movie' }, m)) });
    }
    const im = /^\/tmdb\/(tv|movie)\/(\d+)\/images$/.exec(p);
    if (im) { const i = Number(im[2]) % 100; return json(res, { logos: i < 3 ? [{ file_path: `/l${i}.png`, iso_639_1: 'en', vote_average: 5 }] : [] }); }
    if (p === '/tmdb/configuration') return json(res, { images: {} });
    let m = /^\/img\/w\d+\/b(\d)\.jpg$/.exec(p);
    if (m) return image(res, `show${m[1]}.jpg`, 'image/jpeg');
    m = /^\/img\/w\d+\/l(\d)\.png$/.exec(p);
    if (m) return image(res, `logo${m[1]}.png`, 'image/png');
    res.writeHead(404); res.end();
  }).listen(PORT, '127.0.0.1');
  process.env.HOMEPLUS_TMDB = `${BASE}/tmdb`;
  process.env.HOMEPLUS_TMDB_IMAGES = `${BASE}/img`;
  process.env.HOMEPLUS_PREVIEW_ART = process.env.HOMEPLUS_PREVIEW_ART || BASE; // its pictures, as above
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.tmdbKey = 'preview-key';
  cfg.tmdbRegion = 'US';
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}

// HOMEPLUS_PREVIEW_YOUTUBE: a stand-in Google (its sign-in, and the Data API's subscriptions, playlist items and
// videos) with four channels' new videos, a Short and a live stream among them, and a client on the keys page.
// "signin": nobody's signed in yet, and the code is never entered; anything else: signed in already.
if (process.env.HOMEPLUS_PREVIEW_YOUTUBE) {
  const http = require('http');
  const PORT = 47903, BASE = `http://127.0.0.1:${PORT}`;
  const json = (res, code, o) => { res.writeHead(code, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(o)); };
  const CHANNELS = ['Field Notes', 'Kitchen Theory', 'Low Orbit', 'Trail Days'];
  const channelId = (i) => `UC${String(i).repeat(22)}`;
  /* [channel, title, seconds, hours ago, live]; the pictures are the preview's shows (the stub https.get, above) */
  const VIDEOS = [
    [2, 'What Happens to Light Near a Black Hole', 14 * 60 + 12, 3],
    [1, 'The Perfect Loaf, Explained', 18 * 60 + 40, 5],
    [0, 'Building a Cabin by Hand: Year One', 24 * 60 + 5, 20],
    [3, 'Three Days on the Coastal Path', 42 * 60, 50],
    [1, 'One Pan, Four Dinners', 45, 1], /* a Short: left out */
    [3, 'Live from the Summit', 0, 0.5, 'live'], /* live: left out */
    [0, 'Wiring the Workshop', 31 * 60 + 30, 100]
  ].map(([c, title, seconds, hours, live], i) => ({ id: `previewvid${i}`, c, title, seconds, live, pic: i % 5,
    at: new Date(Date.now() - hours * 3600 * 1000).toISOString(),
    description: `${title}. A look at how it came together, from the first sketch to the last day.\nhttps://example.com/notes\n#preview` }));
  http.createServer((req, res) => {
    let body = '';
    req.on('data', (d) => { body += d; });
    req.on('end', () => {
      const url = new URL(req.url, BASE), p = url.pathname, q = url.searchParams;
      if (p === '/device/code') {
        return json(res, 200, { device_code: 'preview-device', user_code: 'HPL-STV-QRCD', verification_url: 'https://www.google.com/device',
          expires_in: 1800, interval: 5 });
      }
      if (p === '/token') {
        if (/grant_type=refresh_token/.test(body)) return json(res, 200, { access_token: 'preview-access', expires_in: 3599 });
        return json(res, 428, { error: 'authorization_pending' });
      }
      if (p === '/revoke') return json(res, 200, {});
      if (p === '/youtube/v3/subscriptions') return json(res, 200, { items: CHANNELS.map((_, i) => ({ snippet: { resourceId: { channelId: channelId(i) } } })) });
      if (p === '/youtube/v3/playlistItems') {
        const c = CHANNELS.findIndex((_, i) => q.get('playlistId') === `UULF${channelId(i).slice(2)}`);
        return json(res, 200, { items: VIDEOS.filter((v) => v.c === c).map((v) => ({ contentDetails: { videoId: v.id, videoPublishedAt: v.at } })) });
      }
      if (p === '/youtube/v3/videos') {
        const ids = (q.get('id') || '').split(',');
        return json(res, 200, { items: VIDEOS.filter((v) => ids.includes(v.id)).map((v) => ({ id: v.id,
          snippet: { title: v.title, channelTitle: CHANNELS[v.c], description: v.description, liveBroadcastContent: v.live || 'none',
            thumbnails: { maxres: { url: `https://i.ytimg.com/vi/tt000000${v.pic}/maxresdefault.jpg` } } },
          contentDetails: { duration: v.live ? 'P0D' : `PT${Math.floor(v.seconds / 60)}M${v.seconds % 60}S` } })) });
      }
      res.writeHead(404); res.end();
    });
  }).listen(PORT, '127.0.0.1');
  process.env.HOMEPLUS_GOOGLE_OAUTH = BASE;
  process.env.HOMEPLUS_YOUTUBE_API = `${BASE}/youtube/v3`;
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  Object.assign(cfg, { youtubeClientId: 'preview.apps.googleusercontent.com', youtubeClientSecret: 'preview-secret' },
    process.env.HOMEPLUS_PREVIEW_YOUTUBE === 'signin' ? {} : { youtubeAccess: 'preview-access', youtubeRefresh: 'preview-refresh', youtubeExpires: Date.now() + 3600 * 1000 });
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}

// HOMEPLUS_PREVIEW_STREMIO_ORIGIN: Stremio's app is Stremio Origin, as on the C3, its receiver a stand-in
// (stremio-origin.js: its code is 4821) on 47904; "paired": Home+ is paired with it already
const ORIGIN = process.env.HOMEPLUS_PREVIEW_STREMIO_ORIGIN;
if (ORIGIN) {
  const token = 'f'.repeat(32);
  require('./stremio-origin')({ tokens: ORIGIN === 'paired' ? [token] : [] }).listen(47904);
  process.env.HOMEPLUS_STREMIO_ORIGIN = '127.0.0.1:47904';
  if (ORIGIN === 'paired') {
    const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
    cfg.stremioOriginToken = token;
    fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
  }
}

// HOMEPLUS_PREVIEW_AMBIENT: HyperHDR and PicCap are installed (ambient light): a stand-in HyperHDR
// (its JSON-RPC) and PicCap's service (below), LEDs on and capture running
const ambient = { leds: true, capture: true };
if (process.env.HOMEPLUS_PREVIEW_AMBIENT) {
  const http = require('http');
  const PORT = 47902;
  for (const d of ['hyperhdr', 'piccap']) mkdirSync(path.join(CONFIG_DIR, 'ambient', d));
  process.env.HOMEPLUS_HYPERHDR_DIR = path.join(CONFIG_DIR, 'ambient', 'hyperhdr');
  process.env.HOMEPLUS_PICCAP_DIR = path.join(CONFIG_DIR, 'ambient', 'piccap');
  process.env.HOMEPLUS_HYPERHDR = `http://127.0.0.1:${PORT}/json-rpc`;
  http.createServer((req, res) => {
    let body = '';
    req.on('data', (c) => { body += c; });
    req.on('end', () => {
      const cmd = JSON.parse(body || '{}');
      if (cmd.command === 'componentstate') ambient.leds = !!cmd.componentstate.state;
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ success: true, tan: cmd.tan, info: { components: [{ name: 'LEDDEVICE', enabled: ambient.leds }] } }));
    });
  }).listen(PORT, '127.0.0.1');
}

// A stand-in TV for the Control Center: inputs (a soundbar with a PS5 behind it), sound output,
// sleep timer and Wi-Fi, as webOS 23's services answer them; settings changes are kept.
// HOMEPLUS_PREVIEW_NET=wired|none: another connection; HOMEPLUS_PREVIEW_SSID: the Wi-Fi's name;
// HOMEPLUS_PREVIEW_REFUSE=1: the TV refuses changes.
const tv = { soundOutput: 'external_arc', eArcSupport: 'on', sleepMinutes: 0, pictureMode: 'filmMaker', eyeComfortMode: 'off',
  soundMode: 'movie', backlight: 80, energySaving: 'off', gameOptimization: 'off', hdrDynamicToneMapping: 'on' };
// the settings as the C3 describes them (getSystemSettingDesc), playing SDR (so HDR's are inactive)
const DESC = {
  pictureMode: ['personalized', 'vivid', 'normal', 'eco', 'cinema', 'sports', 'game', 'filmMaker', 'expert1', 'expert2'],
  soundMode: ['aiSoundPlus', 'aiSound', 'standard', 'movie', 'news', 'sports', 'music', 'game'],
  backlight: { range: { min: 0, max: 100, interval: 1 } },
  energySaving: ['auto', 'off', 'min', 'med', 'max'],
  gameOptimization: ['on', 'off'],
  hdrDynamicToneMapping: ['on', 'off', 'HGIG']
};
let moved = 0; /* frames of moving video so far (capture.json, below) */
const running = process.env.HOMEPLUS_PREVIEW_RUNNING === undefined ? null : process.env.HOMEPLUS_PREVIEW_RUNNING.split(',').filter(Boolean);
const versions = JSON.parse(process.env.HOMEPLUS_PREVIEW_APP_VERSIONS || '{}');
global.__stubLuna = (uri, params) => {
  if (uri.endsWith('/power/getPowerOnReason') && process.env.HOMEPLUS_PREVIEW_POWER_REASON) {
    const answer = { returnValue: true, reason: process.env.HOMEPLUS_PREVIEW_POWER_REASON };
    const delay = Number(process.env.HOMEPLUS_PREVIEW_POWER_REASON_DELAY || 0);
    return delay ? new Promise((resolve) => setTimeout(() => resolve(answer), delay)) : answer;
  }

  // Real recommendation cards through the service, including Details Off -> On.
  if (process.env.HOMEPLUS_PREVIEW_RECOMMENDATIONS) {
    if (uri.endsWith('/getAllContents')) return { returnValue: true, allContents: [{
      launchPointId: 'netflix_default', contents: ['Northern Lights', 'The Long Orbit'].map((titleText, i) => ({
        type: 'content', titleText, image: { url: process.env.HOMEPLUS_TMDB_IMAGES + '/w1280/b' + i + '.jpg' },
        onClick: { targetAppId: 'netflix', contentId: 'preview-title-' + i }
      }))
    }] };
    if (uri.endsWith('/getAppInfo') && params.id === 'netflix')
      return { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  }
  if (process.env.HOMEPLUS_PREVIEW_YOUTUBE && uri.endsWith('/getAppInfo') && params.id === YOUTUBE)
    return { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } }; /* as the C3's YouTube */
  if (uri.endsWith('/getAllInputStatus')) {
    return { returnValue: true, arcDevice: true, devices: [
      { id: 'HDMI_1', appId: 'com.webos.app.hdmi1', label: 'HDMI 1', hdmiPlugIn: false },
      { id: 'HDMI_2', appId: 'com.webos.app.hdmi2', label: 'Soundbar', spdProductDescription: 'PS5', hdmiPlugIn: true },
      { id: 'HDMI_3', appId: 'com.webos.app.hdmi3', label: 'HDMI 3', hdmiPlugIn: false }] };
  }
  if (uri.endsWith('/getSystemSettingDesc')) {
    const key = params.keys[0], d = DESC[key];
    if (!d) return { returnValue: false, errorText: 'no such key' };
    return { returnValue: true, results: [{ key, ui: { active: key !== 'hdrDynamicToneMapping' && key !== 'gameOptimization' },
      values: d.range ? { range: d.range } : { arrayExt: d.map((value) => ({ value, visible: true, active: true })) } }] };
  }
  if (uri.endsWith('/getSystemSettings')) return { returnValue: true, settings: (params.keys || []).reduce((o, k) => Object.assign(o, { [k]: tv[k] }), {}) };
  if (uri.endsWith('/timer/sleep/getRemainTime')) return Object.assign({ returnValue: true, sleepTimeSecond: 0 }, tv.sleepMinutes ? { sleepTimeMinute: tv.sleepMinutes } : {});
  if (uri.endsWith('/timer/sleep/add')) {
    if (process.env.HOMEPLUS_PREVIEW_REFUSE) return { returnValue: false, errorText: 'refused' };
    tv.sleepMinutes = params.sleepTimeMinute;
    return { returnValue: true };
  }
  if (uri.endsWith('/setSystemSettings')) {
    if (process.env.HOMEPLUS_PREVIEW_REFUSE) return { returnValue: false, errorText: 'refused' };
    Object.assign(tv, params.settings);
    return { returnValue: true };
  }
  if (uri.endsWith('connectionmanager/getStatus')) {
    const net = process.env.HOMEPLUS_PREVIEW_NET;
    if (net === 'wired') return { returnValue: true, wired: { state: 'connected' }, wifi: { state: 'disconnected' } };
    if (net === 'none') return { returnValue: true, wired: { state: 'disconnected' }, wifi: { state: 'disconnected' } };
    return { returnValue: true, wifi: { state: 'connected', ssid: process.env.HOMEPLUS_PREVIEW_SSID || 'Home Wi-Fi' } };
  }
  if (/\/power\/(powerOff|turnOffScreen)$/.test(uri)) return { returnValue: true };
  // the Control Center over other apps: LG's system UI manager, and a frame of the video for its glass
  if (/systemUIManager\/(launch|closeByAppId)$/.test(uri)) return { returnValue: true };
  if (uri === 'luna://com.webos.service.capture/executeOneShot') {
    // <assets>/capture.json, when it's there: what the TV gives for each method: "picture" (the
    // default: the same one each time, as a still screen or a paused video), "moving" (another each
    // time, as video), "black" (video it couldn't capture), "busy" (its one video capture taken, as
    // PicCap takes it), "piccap": busy, or black, while the stand-in PicCap captures, a picture once
    // it's stopped, or "never" (no answer); and "ms": {"<method>": how long it takes}. Each answer is a
    // line in <assets>/captures.log: its file, method, kind, and when it was asked for and answered. It
    // makes the folder it writes in if that has gone (the TV might): what Home+ deletes must stay deleted.
    let how = {};
    try { how = JSON.parse(fs.readFileSync(path.join(assets, 'capture.json'), 'utf8')); } catch (e) { /* the defaults */ }
    let kind = how[params.method] || 'picture';
    if (kind === 'piccap') kind = !ambient.capture ? 'picture' : params.method === 'VIDEO' ? 'busy' : 'black';
    if (kind === 'never') return new Promise(() => {});
    const start = Date.now(), rgb = kind === 'black' ? [0, 0, 0] : kind === 'moving' ? [100 + (moved++ * 37) % 140, 120, 160] : [90, 120, 160];
    const answer = () => {
      let r = { returnValue: false, errorCode: 2, errorText: 'ERROR_NOT_INITIALIZED' };
      if (kind !== 'busy') {
        try {
          mkdirSync(path.dirname(params.path));
          fs.writeFileSync(params.path, png(params.width, params.height, () => rgb));
          r = { returnValue: true, capturedWidth: params.width, capturedHeight: params.height };
        } catch (e) {
          r = { returnValue: false, errorText: e.code || e.message };
        }
      }
      fs.appendFileSync(path.join(assets, 'captures.log'), JSON.stringify({ path: params.path, method: params.method, kind, start, end: Date.now() }) + '\n');
      return r;
    };
    const ms = (how.ms || {})[params.method];
    return ms ? new Promise((done) => setTimeout(() => done(answer()), ms)) : answer();
  }
  if (process.env.HOMEPLUS_PREVIEW_AMBIENT) { /* PicCap's service */
    if (uri === 'luna://org.webosbrew.piccap.service/status') return { returnValue: true, isRunning: ambient.capture };
    const m = /^luna:\/\/org\.webosbrew\.piccap\.service\/(start|stop)$/.exec(uri);
    if (m) { ambient.capture = m[1] === 'start'; return { returnValue: true }; }
  }
  // HOMEPLUS_PREVIEW_APP_VERSIONS (tests): {"<app id>": "<version>"}, as getAppInfo gives an app's
  if (uri.endsWith('/getAppInfo') && versions[params.id]) return { returnValue: true, appInfo: { id: params.id, version: versions[params.id] } };
  // Recents: Netflix, YouTube and Spotify were opened; webOS also runs Disney+ in the background.
  // HOMEPLUS_PREVIEW_RUNNING (tests): the apps it runs instead, and one of them closed stops, HOMEPLUS_PREVIEW_QUIT_MS
  // later (as an app takes a moment to quit), or never ("never": one that won't)
  if (running && uri === 'luna://com.webos.applicationManager/closeByAppId') {
    const ms = process.env.HOMEPLUS_PREVIEW_QUIT_MS;
    if (ms !== 'never') setTimeout(() => { if (running.indexOf(params.id) >= 0) running.splice(running.indexOf(params.id), 1); }, Number(ms) || 0);
    return { returnValue: true };
  }
  if (uri.endsWith('/running')) return { returnValue: true, running: (running || ['netflix', YOUTUBE, 'spotify', 'disney']).map((id) => ({ id })) };
  return null;
};
if (HOME_MODEL) {
  const home = { defaults: { home: STOCK_HOME, browser: 'browser' }, foreground: HOME_APP };
  global.__stubHomeCall = (uri, params, service) => {
    const front = (id) => {
      home.foreground = id;
      if (service.front) setImmediate(() => service.front.emit('response', { payload: { appId: id } }));
      return { returnValue: true };
    };
    if (uri === 'luna://com.webos.service.systemprofile/getProfiles') return {
      returnValue: true, profiles: { defaultApps: { support: HOME_MODEL !== 'unsupported', categories: { home: STOCK_HOME } } }
    };
    if (uri.endsWith('/getAppInfo') && [HOME_APP, STOCK_HOME].includes(params.id)) return {
      returnValue: true, appInfo: { id: params.id, appCategory: ['home'] }
    };
    if (uri.endsWith('/getSystemSettings') && (params.keys || []).includes('defaultApps')) return {
      returnValue: true, settings: { defaultApps: Object.assign({}, home.defaults) }
    };
    if (uri.endsWith('/setSystemSettings') && params.settings.defaultApps) {
      home.defaults = Object.assign({}, params.settings.defaultApps); return { returnValue: true };
    }
    if (uri.endsWith('/setDefaultApp')) {
      if (HOME_MODEL === 'failure') return { returnValue: false, errorText: 'This TV refused the default Home change' };
      if (HOME_MODEL === 'pending' && params.appId === HOME_APP) {
        fs.writeFileSync(path.join(CONFIG_DIR, 'default-pending'), '');
        return new Promise((resolve) => {
          const timer = setInterval(() => {
            if (!fs.existsSync(path.join(CONFIG_DIR, 'release-default'))) return;
            clearInterval(timer); home.defaults.home = params.appId; resolve({ returnValue: true });
          }, 25);
        });
      }
      home.defaults.home = params.appId; return { returnValue: true };
    }
    if (uri.endsWith('/getForegroundAppInfo')) return { returnValue: true, appId: home.foreground };
    if (uri.endsWith('/launchDefaultApp')) return front(home.defaults.home || STOCK_HOME);
    if (uri.endsWith('/launch')) return front(params.id);
    return null;
  };
}
if (!process.env.HOMEPLUS_RECENTS_FILE) { /* (tests may give one of their own) */
  process.env.HOMEPLUS_RECENTS_FILE = path.join(CONFIG_DIR, 'recents.json');
  fs.writeFileSync(process.env.HOMEPLUS_RECENTS_FILE, JSON.stringify({ [YOUTUBE]: Date.now() - 60000, netflix: Date.now() - 120000, spotify: Date.now() - 600000 }));
}

const BUILT_IN = ['com.webos.app.hdmi1', 'com.palm.app.settings', 'browser']; /* LG's own: they can't be deleted */
// HOMEPLUS_PREVIEW_NO_APPS: webOS lists no apps, so the launcher never gets its list
global.__stubApps = process.env.HOMEPLUS_PREVIEW_NO_APPS ? [] : APPS.map(([id, title]) => ({
  id: ORIGIN && id === 'stremio' ? 'tv.stremioorigin.app' : id, title: ORIGIN && id === 'stremio' ? 'Stremio Origin' : title, /* (Stremio's picture) */
  version: '1.0', folderPath: assets, icon: `${id}.png`, iconColor: COLORS[id] || '',
  removable: !BUILT_IN.includes(id), systemApp: BUILT_IN.includes(id)
}));
// Test-only fake web LG Home and mount commands; never mount on the host.
if (process.env.HOMEPLUS_PREVIEW_REDIRECT) {
  const folder = path.join(assets, 'lg-home');
  mkdirSync(folder);
  fs.writeFileSync(path.join(folder, 'appinfo.json'), JSON.stringify({ type: 'web', main: 'index.html' }));
  fs.writeFileSync(path.join(folder, 'index.html'), 'LG Home');
  global.__stubApps.push({ id: 'com.webos.app.home', folderPath: folder });
  const read = fs.readFileSync;
  /* /proc/self/mountinfo: a test's assets/mountinfo (binds an earlier run left, say), or nothing */
  const mountinfo = path.join(assets, 'mountinfo');
  fs.readFileSync = (file, ...args) => file === '/proc/mounts' ? ''
    : file === '/proc/self/mountinfo' ? (fs.existsSync(mountinfo) ? read(mountinfo, ...args) : '') : read(file, ...args);
  const cp = require('child_process'), exec = cp.execFile;
  cp.execFile = (cmd, args, cb) => {
    if (cmd !== 'mount' && cmd !== 'umount') return exec(cmd, args, cb);
    fs.appendFileSync(path.join(assets, 'mount-calls'), JSON.stringify({ cmd, args }) + '\n');
    const fail = cmd === 'umount' && fs.existsSync(path.join(assets, 'fail-umount'));
    if (!fail && cmd === 'umount' && fs.existsSync(mountinfo)) { /* the top bind there goes from the table */
      const lines = read(mountinfo, 'utf8').split('\n'), at = lines.map((l) => l.split(' ')[4]).lastIndexOf(args[0]);
      if (at >= 0) fs.writeFileSync(mountinfo, lines.filter((l, i) => i !== at).join('\n'));
    }
    setImmediate(() => cb(fail ? new Error('simulated unmount failure') : null, '', ''));
  };
}
// HOMEPLUS_PREVIEW_OLD: the old Home+'s service on Home+'s port (com.github.pmiraka.homeplus, its id up to
// 0.14.0, installed beside the new one)
if (process.env.HOMEPLUS_PREVIEW_OLD) require(path.join(serviceDir, 'package.json')).name = 'com.github.pmiraka.homeplus.service';
// Release checks use the production controller and HTTP route. The preview replaces only GitHub IO.
{
  const mod = require(path.join(serviceDir, 'updates'));
  const create = mod.createUpdates;
  const mode = UPDATE_MODE;
  const realWorker = process.env.HOMEPLUS_PREVIEW_UPDATE_REAL_WORKER === '1';

  function updateFiles(archive, version) {
    const files = {};
    const add = (index, name, value, mode) => {
      files[archive.roots[index] + '/' + name] = {
        mode: mode || 0o644,
        data: Buffer.from(typeof value === 'object' ? JSON.stringify(value) : value)
      };
    };
    add(0, 'appinfo.json', { id: HOME_APP, version, type: 'native', main: 'homeplus', appCategory: ['home'] });
    add(0, 'homeplus', 'native-' + version, 0o755);
    add(1, 'package.json', { name: HOME_APP + '.service', version });
    add(1, 'services.json', { id: HOME_APP + '.service' });
    add(1, 'service.js', 'service-' + version);
    add(2, 'packageinfo.json', { id: HOME_APP, app: HOME_APP, version, services: [HOME_APP + '.service'] });
    return files;
  }

  function withProvenance(archive, files, version, upstreamCommit) {
    const fileHashes = {};
    for (const name of Object.keys(files)) {
      const entry = files[name];
      if (entry.directory || name.endsWith('/update-info.json')) continue;
      const index = archive.roots.findIndex(prefix => name.indexOf(prefix + '/') === 0);
      if (index < 0 || index > 2) continue;
      const prefix = ['application', 'service', 'package'][index];
      fileHashes[prefix + '/' + name.slice(archive.roots[index].length + 1)] = archive.hash(entry.data);
    }
    files[archive.roots[0] + '/update-info.json'] = { mode: 0o644, data: Buffer.from(JSON.stringify({
      schemaVersion: 1,
      upstream: { repository: 'pbalazaar/home-plus', version, tag: 'v' + version, commit: upstreamCommit },
      source: { repository: 'preview/home-plus', commit: 'b'.repeat(40), base: 'c'.repeat(40), bases: ['c'.repeat(40)] },
      customised: true,
      customisations: ['native/src/updates.c'],
      updater: true,
      fileHashes
    })) };
    return files;
  }

  function installFiles(archive, entries, directories) {
    for (const name of Object.keys(entries)) {
      const index = archive.roots.findIndex(prefix => name.indexOf(prefix + '/') === 0);
      const file = path.join(directories[index], name.slice(archive.roots[index].length + 1));
      if (entries[name].directory) mkdirSync(file);
      else { mkdirSync(path.dirname(file)); fs.writeFileSync(file, entries[name].data, { mode: entries[name].mode }); }
    }
  }

  function realUpdateFixture() {
    const archive = require(path.join(serviceDir, 'update-archive'));
    const release = require(path.join(serviceDir, 'update-release'));
    const guard = require(path.join(serviceDir, 'default-home-guard'));
    const remove = require(path.join(serviceDir, 'remove'));
    const childProcess = require('child_process');
    const elevate = '/media/developer/apps/usr/palm/services/org.webosbrew.hbchannel.service/elevate-service';
    const lunaSend = '/usr/bin/luna-send', access = fs.accessSync;
    fs.accessSync = function (file) {
      if (file === elevate || file === lunaSend) return;
      return access.apply(this, arguments);
    };
    const fixtureDir = path.join(assets, 'real-update');
    remove.rmSync(fixtureDir, { recursive: true, force: true });
    const directories = ['application', 'service', 'package'].map(name => path.join(fixtureDir, name));
    const preserved = mode === 'preserved';
    const installedFiles = updateFiles(archive, '0.26.0');
    const targetFiles = updateFiles(archive, '99.0.0');
    if (preserved) {
      withProvenance(archive, installedFiles, '0.26.0', 'a'.repeat(40));
      withProvenance(archive, targetFiles, '99.0.0', 'd'.repeat(40));
    }
    installFiles(archive, installedFiles, directories);
    const target = archive.pack(targetFiles, '99.0.0');
    const stateDir = path.join(fixtureDir, 'state'), initDir = path.join(fixtureDir, 'init.d');
    mkdirSync(stateDir, 0o700); mkdirSync(initDir, 0o700);
    process.env.HOMEPLUS_UPDATE_DIR = stateDir;
    const receipt = process.env.HOMEPLUS_PREVIEW_UPDATE_RECEIPT || path.join(fixtureDir, 'receipt.json');
    const transaction = path.join(stateDir, 'transaction.json');
    const workerLog = receipt + '.log';
    const probe = path.join(fixtureDir, 'installed-worker-probe.js');
    fs.writeFileSync(probe, "'use strict';\nconst fs=require('fs'),path=require('path');\nconst file=process.argv[2],receipt=process.argv[3],stateDir=path.dirname(file);\nconst worker=require(path.join(stateDir,'update-worker')),archive=require(path.join(stateDir,'update-archive'));\nconst recovery=require(path.join(stateDir,'default-home-guard')),mkdir=require(path.join(stateDir,'mkdir')).mkdirSync;\nconst state=worker.load(file),events=[],health=[];\nfunction install(source,label){return archive.inspect(fs.readFileSync(source),source===state.backup?state.previousVersion:state.artifact.version).then(value=>{\n  for(const name of Object.keys(value.files)){const index=archive.roots.findIndex(prefix=>name.indexOf(prefix+'/')===0),dest=path.join(state.directories[index],name.slice(archive.roots[index].length+1)),entry=value.files[name];\n    if(entry.directory)mkdir(dest);else{mkdir(path.dirname(dest));fs.writeFileSync(dest,entry.data,{mode:entry.mode});}}\n  events.push(label);\n});}\nconst production=worker.production(state,file);\nconst ops={bootId:()=> 'runtime-v2:'+ 'f'.repeat(64),foreground:async()=>'com.github.pbalazaar.homeplus',\n  installTarget:()=>install(state.targetFile,'install-target'),installBackup:()=>install(state.backup,'install-backup'),\n  elevate:async()=>events.push('elevate'),health:async version=>{await new Promise(resolve=>setTimeout(resolve,4000));\n    const app=JSON.parse(fs.readFileSync(path.join(state.directories[0],'appinfo.json'))),svc=JSON.parse(fs.readFileSync(path.join(state.directories[1],'package.json')));\n    if(app.version!==version||svc.version!==version)throw new Error('fixture exact-version health failed');health.push(version);events.push('health-'+version);},\n  enter:async()=>{events.push('normal-entry');return true;},restoreHome:async()=>{fs.copyFileSync(process.env.HOMEPLUS_TOKEN_FILE,path.join(state.directories[0],'api-token'));await production.restoreHome();events.push('live-home-restore');},\n  fallback:async()=>events.push('fallback')};\nworker.run(file,ops).then(async()=>{const final=worker.load(file),backup=await archive.inspect(fs.readFileSync(final.backup),final.previousVersion);\n  const config=JSON.parse(fs.readFileSync(final.configPath)),saved=JSON.parse(fs.readFileSync(final.configBackup));\n  recovery.atomic(receipt,{phase:final.phase,active:final.active,backupHash:archive.hash(fs.readFileSync(final.backup)),expectedBackupHash:final.backupHash,\n    backupFiles:Object.keys(backup.inventory).length,installedVersion:JSON.parse(fs.readFileSync(path.join(final.directories[0],'appinfo.json'))).version,\n    health,events,homeRestored:config.homeMode===saved.homeMode&&config.homeOverride===saved.homeOverride});\n},error=>{console.error(error.stack||error);try{console.error(JSON.stringify(worker.load(file)));}catch(ignored){}process.exitCode=1;});\n");
    guard.luna = async (uri, params) => {
      if (uri.endsWith('/getConfiguration')) {
        const answer = { returnValue: true }; answer['root'] = true; return answer;
      }
      if (!uri.endsWith('/exec') || !params)
        throw new Error('Unexpected preview recovery request');
      if (params.command.indexOf(' --version') >= 0) return { returnValue: true };
      if (params.command.indexOf(' --start ') < 0) throw new Error('Unexpected preview recovery command');
      const fd = fs.openSync(workerLog, 'a', 0o600);
      const child = childProcess.spawn(process.execPath, [probe, transaction, receipt], {
        detached: true, stdio: ['ignore', fd, fd], env: process.env
      });
      child.unref(); fs.closeSync(fd);
      return { returnValue: true };
    };
    const sha256 = archive.hash(target);
    const artifact = { version: '99.0.0', size: target.length, sha256,
      url: preserved ?
        'https://github.com/preview/home-plus/releases/download/upstream-v99.0.0/com.github.pbalazaar.homeplus_99.0.0_' +
          'b'.repeat(12) + '_' + sha256.slice(0, 12) + '_all.ipk' :
        'https://github.com/pbalazaar/home-plus/releases/download/v99.0.0/com.github.pbalazaar.homeplus_99.0.0_all.ipk' };
    release.download = async (url, size) => {
      if (url !== artifact.url || size !== target.length) throw new Error('Unexpected preview package request');
      return target;
    };
    return { artifact, options: { appDir: directories[0], serviceDir: directories[1], packageDir: directories[2],
      stateDir, initDir, homeStateFile: path.join(fixtureDir, 'home-state.json') } };
  }

  mod.createUpdates = opts => {
    const fixture = realWorker ? realUpdateFixture() : null;
    const overrides = {
      startupDelay: mode ? Number(process.env.HOMEPLUS_PREVIEW_UPDATE_STARTUP || 600000) : 86400000,
      fetchRelease: async () => {
        if (!mode) throw new Error('Update checks are offline in the default preview.');
        if (mode === 'checking') await new Promise(resolve => setTimeout(resolve, 10000));
        if (mode === 'error') throw new Error('Preview release server unavailable');
        const upstreamArtifact = fixture && mode !== 'preserved' ? fixture.artifact :
          { version: '99.0.0', size: 1024, sha256: 'e'.repeat(64),
            url: 'https://github.com/pbalazaar/home-plus/releases/download/v99.0.0/com.github.pbalazaar.homeplus_99.0.0_all.ipk' };
        const upstream = { repository: 'pbalazaar/home-plus', version: '99.0.0', tag: 'v99.0.0', commit: 'd'.repeat(40),
          notes: 'Preview release notes', artifact: upstreamArtifact };
        if (mode !== 'preserved') return upstream;
        const source = { repository: 'preview/home-plus', commit: 'b'.repeat(40), base: 'c'.repeat(40), bases: ['c'.repeat(40)] };
        const artifact = fixture ? fixture.artifact : (() => {
          const hash = 'f'.repeat(64);
          return { version: '99.0.0', size: 2048, sha256: hash,
            url: 'https://github.com/preview/home-plus/releases/download/upstream-v99.0.0/com.github.pbalazaar.homeplus_99.0.0_' +
              source.commit.slice(0, 12) + '_' + hash.slice(0, 12) + '_all.ipk' };
        })();
        return { upstream, resultMessage: '', result: { schemaVersion: 1, status: 'ready', upstream,
          source, customisations: ['native/src/updates.c'], conflicts: [], message: 'Custom changes were applied cleanly.',
          artifact } };
      },
      foreground: () => true
    };
    overrides['isRoot'] = () => true;
    if (fixture) Object.assign(overrides, fixture.options);
    else {
      if (UPDATE_PACKAGE_DIR) overrides.packageDir = UPDATE_PACKAGE_DIR;
      overrides.launchWorker = async options => {
        if (process.env.HOMEPLUS_PREVIEW_UPDATE_LOG) fs.appendFileSync(process.env.HOMEPLUS_PREVIEW_UPDATE_LOG,
          JSON.stringify({ worker: true, artifact: options.artifact }) + '\n');
      };
    }
    const controller = create(Object.assign({}, opts, overrides));
    const act = controller.act;
    controller.act = async body => {
      if (process.env.HOMEPLUS_PREVIEW_UPDATE_LOG) fs.appendFileSync(process.env.HOMEPLUS_PREVIEW_UPDATE_LOG, JSON.stringify(body) + '\n');
      return act(body);
    };
    return controller;
  };
}
require(path.join(serviceDir, 'service.js'));
