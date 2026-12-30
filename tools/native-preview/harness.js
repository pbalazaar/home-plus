// Runs the real Home+ service on this machine with a stand-in webOS (its luna bus, src/luna_mock.c's other end),
// fake apps and fake Stremio data, so the launcher can be previewed and the service tested.
// usage: node harness.js <assetsDir> <serviceDir>
// The service is <serviceDir>/build/<linux or darwin>/homeplus-service (`make -C service`), or HOMEPLUS_SERVICE_BIN.
'use strict';
const fs = require('fs');
const http = require('http');
const net = require('net');
const path = require('path');
const { spawn } = require('child_process');
const { URL } = require('url');
const { png } = require('./png');

const [assets, serviceDir] = process.argv.slice(2);
const SERVICE_BIN = process.env.HOMEPLUS_SERVICE_BIN || path.join(serviceDir, 'build', process.platform, 'homeplus-service');
if (!fs.existsSync(SERVICE_BIN)) {
  process.stderr.write(`harness: no ${SERVICE_BIN}: build it first (make -C service)\n`);
  process.exit(1);
}
if (process.env.HOMEPLUS_TVMAZE === undefined) process.env.HOMEPLUS_TVMAZE = '';
if (process.env.HOMEPLUS_CINEMETA === undefined) process.env.HOMEPLUS_CINEMETA = '';
// The stand-in servers started below: the service starts once they listen, and they go when it does
const closers = [];
const readyPromises = [];
const activeTimers = new Set();
function addTimer(fn, ms) {
  const t = setTimeout(() => { activeTimers.delete(t); fn(); }, ms);
  activeTimers.add(t);
  return t;
}
function addInterval(fn, ms) {
  const t = setInterval(fn, ms);
  activeTimers.add(t);
  return t;
}
function trackServer(srv, port) {
  const sockets = new Set();
  srv.on('connection', (s) => { sockets.add(s); s.on('close', () => sockets.delete(s)); });
  closers.push(() => {
    sockets.forEach((s) => s.destroy());
    try { srv.close(); } catch (e) { /* closed */ }
  });
  readyPromises.push(new Promise((resolve) => {
    srv.on('error', (e) => { process.stderr.write(`harness: ${e.message}\n`); resolve(); }); /* (another harness has it: its stand-ins do) */
    srv.listen(port, '127.0.0.1', resolve);
  }));
  return srv;
}
const APPS = fs.readFileSync(path.join(assets, 'apps.txt'), 'utf8').trim().split(',').map((s) => s.split('|'));
// HOMEPLUS_PREVIEW_EMBY: Emby's app too (with HOMEPLUS_PREVIEW_MEDIA: first in the dock, its server there)
const EMBY = !!process.env.HOMEPLUS_PREVIEW_EMBY;
if (EMBY) APPS.push(['emby', 'Emby']);
/* YouTube, by the id it has on this list: the preview's is its real one (tests' lists may call it "youtube") */
const YOUTUBE = APPS.some(([id]) => id === 'youtube.leanback.v4') ? 'youtube.leanback.v4' : 'youtube';
const COLORS = { netflix: '#E50914', prime: '#00A8E1', disney: '#113CCF', hdmi1: '#3A3A40' };

// Stremio: a signed-in config and five shows mid-watch. The config lives in HOMEPLUS_CONFIG_DIR
// when it's set (tests, and run.sh, which need no root), else where the TV keeps it.
const CONFIG_DIR = process.env.HOMEPLUS_CONFIG_DIR || '/var/lib/homeplus';
const CONFIG_FILE = path.join(CONFIG_DIR, 'config.json');
fs.mkdirSync(CONFIG_DIR, { recursive: true });
// A modeled newer TV for the default-Home scenes and API integration checks. No production switch.
const HOME_MODEL = process.env.HOMEPLUS_PREVIEW_DEFAULT_HOME;
const HOME_APP = 'com.github.pbalazaar.homeplus', STOCK_HOME = 'com.webos.app.home';
if (HOME_MODEL) {
  process.env.HOMEPLUS_APP_DIR = process.env.HOMEPLUS_APP_DIR || path.join(CONFIG_DIR, 'app');
  process.env.HOMEPLUS_DEFAULT_HOME_DIR = process.env.HOMEPLUS_DEFAULT_HOME_DIR || path.join(CONFIG_DIR, 'default-home');
  process.env.HOMEPLUS_INITD_DIR = process.env.HOMEPLUS_INITD_DIR || path.join(CONFIG_DIR, 'init.d');
  process.env.HOMEPLUS_RUNTIME_DIR = process.env.HOMEPLUS_RUNTIME_DIR || path.join(CONFIG_DIR, 'runtime');
  fs.mkdirSync(process.env.HOMEPLUS_APP_DIR, { recursive: true }); fs.mkdirSync(process.env.HOMEPLUS_RUNTIME_DIR, { recursive: true });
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
// HOMEPLUS_PREVIEW_INPUTS: Settings -> Display -> Inputs Row turned on, the row above the dock (Live TV and HDMI 2)
if (process.env.HOMEPLUS_PREVIEW_INPUTS) {
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.prefs = Object.assign({ inputsRow: true }, cfg.prefs);
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}
// HOMEPLUS_PREVIEW_LANGUAGE: the language picked in Home+ (a tag; its file is in HOMEPLUS_LOCALES_DIR).
// HOMEPLUS_PREVIEW_TV_LANGUAGE: the TV's own menu language ("de-DE"), which Automatic follows (below: tv.localeInfo)
if (process.env.HOMEPLUS_PREVIEW_LANGUAGE) {
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.language = process.env.HOMEPLUS_PREVIEW_LANGUAGE;
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}
// HOMEPLUS_PREVIEW_TRAKT: Trakt's sign-in can be started (its Client ID is there), with a stand-in for Trakt on 47905:
// nobody enters its code, which runs out after 2 s
if (process.env.HOMEPLUS_PREVIEW_TRAKT) {
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.traktClientId = 'preview';
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
  const code = { device_code: 'preview-device', user_code: '5055CC52', verification_url: 'https://trakt.tv/activate',
    expires_in: 2, interval: 5 };
  require('http').createServer((req, res) => {
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify(req.url === '/oauth/device/code' ? code : { result: req.url.endsWith('datastoreGet') ? library : {} }));
  }).listen(47905, '127.0.0.1');
  process.env.HOMEPLUS_PREVIEW_HTTPS = 'http://127.0.0.1:47905'; /* (what Stremio is asked comes here too) */
}
// HOMEPLUS_PREVIEW_PEOPLE: three people share the TV: Anna, whose accounts are in use, Bea with only Stremio and Home+ as she's
// made it, and Émile with none. Anna and Bea have pictures of their own
if (process.env.HOMEPLUS_PREVIEW_PEOPLE) {
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.people = { now: '1', last: 3, list: [{ id: '1', name: 'Anna', color: 0 },
    { id: '2', name: 'Bea', color: 3, own: { stremioAuthKey: 'preview',
      prefs: { iconLook: 'tinted', iconTint: 'purple', columns: 5, showNames: true }, layout: { order: ['stremio', YOUTUBE], hidden: [] } } }, { id: '3', name: 'Émile', color: 2, own: {} }] };
  for (const p of cfg.people.list.slice(0, 2)) { /* (Émile has none: his initial) */
    const face = fs.readFileSync(path.join(assets, `face-${p.id}.jpg`));
    fs.writeFileSync(path.join(CONFIG_DIR, `face-${p.id}.jpg`), face);
    p.picture = require('crypto').createHash('sha1').update(face).digest('hex').slice(0, 16);
  }
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}
// The Top Shelf's lists from the run before (service/src/kept.c) go with its config
if (!process.env.HOMEPLUS_PREVIEW_KEEP_CONFIG) for (const f of ['top-shelf', 'top-shelf-2', 'top-shelf-3']) fs.rmSync(path.join(CONFIG_DIR, f), { force: true });
if (!process.env.HOMEPLUS_PREVIEW_KEEP_CONFIG) for (const f of ['wallpaper-2.jpg', 'wallpaper-3.jpg']) fs.rmSync(path.join(CONFIG_DIR, f), { force: true });
// HOMEPLUS_PREVIEW_WALLPAPER: a picture of the owner's own is there already, as a phone sent it (the assets'
// wallpaper.jpg): behind apps that have no artwork, and behind the apps below the first row. Without it there's
// none, whatever the run before left.
{
  const kept = path.join(CONFIG_DIR, 'wallpaper.jpg');
  if (process.env.HOMEPLUS_PREVIEW_WALLPAPER) fs.copyFileSync(path.join(assets, 'wallpaper.jpg'), kept);
  else if (!process.env.HOMEPLUS_PREVIEW_KEEP_CONFIG) try { fs.unlinkSync(kept); } catch (e) { /* (none) */ }
}
// HOMEPLUS_PREVIEW_IMMICH: an Immich server on 47906 (immich.js), with an album whose share link a phone can send,
// http://127.0.0.1:47906/share/preview: the assets' pictures, and a portrait among them. With HOMEPLUS_PREVIEW_WALLPAPER
// too, the wallpaper that's there is the first of them. "away": the album is there, and its server isn't.
if (process.env.HOMEPLUS_PREVIEW_IMMICH) {
  const photo = (id, month, ratio, file) => ({ id, month, ratio, jpeg: fs.readFileSync(path.join(assets, file)) });
  const album = { key: 'preview', slug: 'holidays', name: 'Holidays 2026', photos: [photo('hills', '2026-07-01', 1.778, 'wallpaper.jpg'),
    photo('lake', '2026-07-01', 1.778, 'album-lake.jpg'), photo('door', '2026-05-01', 0.75, 'album-lake.jpg'), photo('coast', '2026-05-01', 1.333, 'album-coast.jpg')] };
  const answer = require('./immich')(album);
  if (process.env.HOMEPLUS_PREVIEW_IMMICH !== 'away') {
    trackServer(http.createServer((req, res) => {
      const r = answer(new URL(req.url, 'http://127.0.0.1'));
      res.writeHead(r.status || 200, { 'Content-Type': r.type || 'application/json' });
      res.end(r.json ? JSON.stringify(r.json) : r.body);
    }), 47906);
  }
  if (process.env.HOMEPLUS_PREVIEW_WALLPAPER) {
    const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
    cfg.immich = { server: 'http://127.0.0.1:47906', key: album.key, album: 'preview', name: album.name, at: 0, asset: 'hills', changed: Date.now() };
    fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
  }
}
// LG Input Hook, where HOMEPLUS_INPUTHOOK_BINDS names its binds: it's running, unless HOMEPLUS_PREVIEW_HOOK says
// "stopped" (its start loads it, as on a TV) or "broken" (webOS doesn't find its service). Its service's folder, the mark
// it leaves once loaded and how often Home+ has asked it to start are in <assets>: never this computer's.
const HOOK = process.env.HOMEPLUS_PREVIEW_HOOK;
const HOOK_SERVICE = process.env.HOMEPLUS_INPUTHOOK_SERVICE || path.join(assets, 'org.webosbrew.inputhook.service');
const HOOK_MARK = process.env.HOMEPLUS_INPUTHOOK_MARK || path.join(assets, 'inputhook');
const HOOK_TRIES = process.env.HOMEPLUS_INPUTHOOK_TRIES || path.join(assets, 'inputhook-tries');
Object.assign(process.env, { HOMEPLUS_INPUTHOOK_SERVICE: HOOK_SERVICE, HOMEPLUS_INPUTHOOK_MARK: HOOK_MARK, HOMEPLUS_INPUTHOOK_TRIES: HOOK_TRIES });
if (HOOK) {
  fs.mkdirSync(HOOK_SERVICE, { recursive: true });
  for (const f of [HOOK_MARK, HOOK_TRIES]) fs.rmSync(f, { force: true });
} else fs.writeFileSync(HOOK_MARK, '');
// HOMEPLUS_PREVIEW_CC: a Control Center list to start with, as JSON ([{"id":...,"size":...}])
if (process.env.HOMEPLUS_PREVIEW_CC) {
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.controlCenter = JSON.parse(process.env.HOMEPLUS_PREVIEW_CC);
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}
const SHOWS = ['Severed Signals', 'The Long Orbit', 'Northbound', 'Glass City', 'Midnight Kitchen'];
const ART = process.env.HOMEPLUS_PREVIEW_ART; // the titles' pictures from this server: <ART>/<i> (tests: the image proxy)
const library = SHOWS.map((name, i) => Object.assign({
  _id: `tt000000${i}`, type: i % 2 ? 'movie' : 'series', name, removed: false,
  state: { timeOffset: 600000 * (i + 2), duration: 3000000 + i * 900000, video_id: i % 2 ? '' : `tt000000${i}:${i + 1}:${i + 3}`,
    lastWatched: `2026-10-${20 - i}T10:00:00Z` }
}, ART ? { background: `${ART}/${i}` } : {}));

// HOMEPLUS_PREVIEW_HTTPS: Stremio's and Trakt's APIs, and the pictures' servers, are this server instead (tests: one
// that hangs up halfway through its replies); without it, startPreviewHttpServer()'s, below
// HOMEPLUS_PREVIEW_IMG_MS: pictures take this long to arrive (on the TV: ~250 ms)
const IMG_MS = Number(process.env.HOMEPLUS_PREVIEW_IMG_MS) || 0;
const RECOMMENDATION_ART = process.env.HOMEPLUS_PREVIEW_RECOMMENDATIONS === 'artwork';

// HOMEPLUS_PREVIEW_MEDIA: mock Jellyfin, Plex, Emby and Stremio sign-in servers (Jellyfin and Plex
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
  const mediaSrv = http.createServer((req, res) => {
    const u = new URL(req.url, BASE);
    const p = u.pathname.replace(/^\/emby\//, '/'); // (Emby's routes are Jellyfin's, under /emby)
    // Emby
    if (p === '/Users/AuthenticateByName') return json(res, 200, { AccessToken: 'emby-token', User: { Id: 'u1', Name: 'Paolo' }, ServerId: 's1' });
    if (p === '/Users/u1/Items/Resume') return json(res, 200, { Items: JF.slice(0, 2).reverse() });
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
  });
  trackServer(mediaSrv, PORT);
  process.env.HOMEPLUS_PLEX_TV = process.env.HOMEPLUS_PLEX_CLIENTS = process.env.HOMEPLUS_STREMIO_LINK = BASE;
  process.env.HOMEPLUS_PREVIEW_ART = process.env.HOMEPLUS_PREVIEW_ART || BASE; // its pictures: the service refuses 127.0.0.1's otherwise
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  cfg.jellyfinServer = cfg.embyServer = BASE; // no LAN broadcast in here: the server's address instead
  cfg.layout = { order: (EMBY ? ['emby'] : []).concat(['jellyfin', 'plex', 'stremio']), hidden: [] };
  if (signin) {
    delete cfg.stremioAuthKey;
  } else {
    cfg.jellyfin = { url: BASE, name: 'Living Room', userId: 'u1', user: 'Paolo', token: 'jf-token' };
    cfg.plex = { token: 'plex-token', user: 'paolo', url: BASE, server: 'Media Server', serverToken: 'plex-srv' };
    if (EMBY) cfg.emby = { url: BASE, name: 'Emby', userId: 'u1', user: 'Paolo', token: 'emby-token' };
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
  const tmdbSrv = http.createServer((req, res) => {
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
  });
  trackServer(tmdbSrv, PORT);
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
  /* [channel, title, seconds, hours ago, live]; the pictures are the preview's shows (startPreviewHttpServer(), below) */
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
  const ytSrv = http.createServer((req, res) => {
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
  });
  trackServer(ytSrv, PORT);
  process.env.HOMEPLUS_GOOGLE_OAUTH = BASE;
  process.env.HOMEPLUS_YOUTUBE_API = `${BASE}/youtube/v3`;
  const cfg = JSON.parse(fs.readFileSync(CONFIG_FILE, 'utf8'));
  Object.assign(cfg, { youtubeClientId: 'preview.apps.googleusercontent.com', youtubeClientSecret: 'preview-secret' },
    process.env.HOMEPLUS_PREVIEW_YOUTUBE === 'signin' ? {} : { youtubeAccess: 'preview-access', youtubeRefresh: 'preview-refresh', youtubeExpires: Date.now() + 3600 * 1000 });
  fs.writeFileSync(CONFIG_FILE, JSON.stringify(cfg));
}

// HOMEPLUS_PREVIEW_STREMIO_ORIGIN: Stremio's app is Stremio Origin, as on the C3, its receiver a stand-in
// (stremio-origin.js: its code is 4821) on any free port; "paired": Home+ is paired with it already
const ORIGIN = process.env.HOMEPLUS_PREVIEW_STREMIO_ORIGIN;
if (ORIGIN) {
  const token = 'f'.repeat(32);
  const originSrv = require('./stremio-origin')({ tokens: ORIGIN === 'paired' ? [token] : [] });
  readyPromises.push(originSrv.listen().then(() => { process.env.HOMEPLUS_STREMIO_ORIGIN = `127.0.0.1:${originSrv.port}`; }));
  closers.push(() => { originSrv.close().catch(() => {}); });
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
  for (const d of ['hyperhdr', 'piccap']) fs.mkdirSync(path.join(CONFIG_DIR, 'ambient', d), { recursive: true });
  process.env.HOMEPLUS_HYPERHDR_DIR = path.join(CONFIG_DIR, 'ambient', 'hyperhdr');
  process.env.HOMEPLUS_PICCAP_DIR = path.join(CONFIG_DIR, 'ambient', 'piccap');
  process.env.HOMEPLUS_HYPERHDR = `http://127.0.0.1:${PORT}/json-rpc`;
  const ambSrv = http.createServer((req, res) => {
    let body = '';
    req.on('data', (c) => { body += c; });
    req.on('end', () => {
      const cmd = JSON.parse(body || '{}');
      if (cmd.command === 'componentstate') ambient.leds = !!cmd.componentstate.state;
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ success: true, tan: cmd.tan, info: { components: [{ name: 'LEDDEVICE', enabled: ambient.leds }] } }));
    });
  });
  trackServer(ambSrv, PORT);
}

// A stand-in TV for the Control Center: inputs (a soundbar with a PS5 behind it), sound output,
// sleep timer and Wi-Fi, as webOS 23's services answer them; settings changes are kept.
// HOMEPLUS_PREVIEW_NET=wired|none: another connection; HOMEPLUS_PREVIEW_SSID: the Wi-Fi's name;
// HOMEPLUS_PREVIEW_REFUSE=1: the TV refuses changes.
const tv = { soundOutput: 'external_arc', eArcSupport: 'on', sleepMinutes: 0, pictureMode: 'filmMaker', eyeComfortMode: 'off',
  soundMode: 'movie', backlight: 80, energySaving: 'off', gameOptimization: 'off', hdrDynamicToneMapping: 'on' };
if (process.env.HOMEPLUS_PREVIEW_TV_LANGUAGE) tv.localeInfo = { locales: { UI: process.env.HOMEPLUS_PREVIEW_TV_LANGUAGE } }; // (as settingsservice has it)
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
// HOMEPLUS_PREVIEW_WEBOS4: a TV on webOS 4.0 (2018), by what it lacks. LG's home isn't an app there (below: tvApps), luna
// doesn't know these services, and tvpower can't turn the screen off: an older service does, with an error for an answer.
const WEBOS4 = process.env.HOMEPLUS_PREVIEW_WEBOS4;
const NOT_ON_WEBOS4 = ['systemUIManager', 'systemprofile', 'tvReservationAgent', 'capture'].map((name) => `com.webos.service.${name}`);
/* What such a TV says no to, and how (null: it answers as any other) */
const webos4Refusal = (uri) => {
  const no = (errorText, errorCode = -1) => ({ returnValue: false, errorCode, errorText }), service = uri.split('/')[2];
  if (!WEBOS4) return null;
  if (NOT_ON_WEBOS4.includes(service)) return no(`Service does not exist: ${service}.`);
  if (uri.endsWith('.tvpower/power/turnOffScreen')) return no('Unknown method "turnOffScreen" for category "/power"');
  if (uri.endsWith('.tv.power/turnOffScreen')) return no('the screen is off already', 'POWER_ERROR_0005');
  return null;
};
/* What the stand-in TV answers a call (or a promise of it), or nothing for the plain answer (startMockLunaServer) */
const tvAnswer = (uri, params) => {
  if (uri.endsWith('/power/getPowerOnReason') && process.env.HOMEPLUS_PREVIEW_POWER_REASON) {
    const answer = { returnValue: true, reason: process.env.HOMEPLUS_PREVIEW_POWER_REASON };
    const delay = Number(process.env.HOMEPLUS_PREVIEW_POWER_REASON_DELAY || 0);
    return delay ? new Promise((resolve) => setTimeout(() => resolve(answer), delay)) : answer;
  }

  if (uri === 'luna://org.webosbrew.inputhook.service/start') {
    if (HOOK === 'broken') return { returnValue: false, errorCode: -1, errorText: 'Service does not exist: org.webosbrew.inputhook.service.' };
    fs.writeFileSync(HOOK_MARK, '');
    return { returnValue: true, response: 'Started.' };
  }

  // Real recommendation cards through the service, including Details Off -> On.
  if (process.env.HOMEPLUS_PREVIEW_RECOMMENDATIONS) {
    if (RECOMMENDATION_ART && uri.endsWith('/getAllContents')) {
      const cdn = 'https://images-eu.ssl-images-amazon.com/images/S/pv-target-images/';
      return { returnValue: true, allContents: [{
        launchPointId: 'amazon_default', contents: ['first', 'second'].map((name) => ({
          type: 'content', titleText: name, image: { url: cdn + name + '._FMjpg_._UR480,270_.jpg', width: 480, height: 270 },
          onClick: { targetAppId: 'amazon', contentId: name }
        }))
      }] };
    }
    if (uri.endsWith('/getAllContents')) return { returnValue: true, allContents: [{
      launchPointId: 'netflix_default', contents: ['Northern Lights', 'The Long Orbit'].map((titleText, i) => ({
        type: 'content', titleText, image: { url: process.env.HOMEPLUS_TMDB_IMAGES + '/w1280/b' + i + '.jpg' },
        onClick: { targetAppId: 'netflix', contentId: 'preview-title-' + i }
      }))
    }] };
    if (uri.endsWith('/getAppInfo') && (params.id === 'netflix' || (RECOMMENDATION_ART && params.id === 'amazon')))
      return { returnValue: true, appInfo: { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } };
  }
  if (process.env.HOMEPLUS_PREVIEW_YOUTUBE && uri.endsWith('/getAppInfo') && params.id === YOUTUBE)
    return { returnValue: true, appInfo: process.env.HOMEPLUS_PREVIEW_YOUTUBE === 'adfree' ? {} : { deeplinkingParams: '{"contentTarget":"$CONTENTID"}' } }; /* as the C3's YouTube, or YouTube AdFree without deeplinkingParams */
  if (uri.endsWith('/getAllInputStatus')) {
    /* a test's assets/inputs.json (read at each call: the inputs can change), or the stand-in TV's */
    const inputs = path.join(assets, 'inputs.json');
    if (fs.existsSync(inputs)) return JSON.parse(fs.readFileSync(inputs, 'utf8'));
    return { returnValue: true, arcDevice: true, devices: [
      { id: 'HDMI_1', appId: 'com.webos.app.hdmi1', label: 'HDMI 1', hdmiPlugIn: false },
      { id: 'HDMI_2', appId: 'com.webos.app.hdmi2', label: 'Soundbar', spdProductDescription: 'PS5', hdmiPlugIn: true },
      /* an AV receiver with a player behind it, in use (as an LG G4's HDMI 2): the player is an input of its own */
      { id: 'HDMI_3', appId: 'com.webos.app.hdmi3', label: 'Receiver', spdProductDescription: 'Receiver', hdmiPlugIn: true, lastUniqueId: 11,
        subList: [{ id: 'SIMPLINK', uniqueId: 5, depth: 1, osdName: 'Receiver', cecPower: 'On' },
          { id: 'SIMPLINK', uniqueId: 11, depth: 2, osdName: 'Blu-ray', cecPower: 'On', physicalAddress: 8960 }] }] };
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
          fs.mkdirSync(path.dirname(params.path), { recursive: true });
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
let homeAnswer = () => null; /* ...and what it says about its default Home, asked before tvAnswer */
if (HOME_MODEL) {
  const home = { defaults: { home: STOCK_HOME, browser: 'browser' }, foreground: HOME_APP };
  homeAnswer = (uri, params, toFront) => {
    const front = (id) => {
      home.foreground = id;
      toFront(id);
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
          const timer = addInterval(() => {
            if (!fs.existsSync(path.join(CONFIG_DIR, 'release-default'))) return;
            clearInterval(timer); activeTimers.delete(timer); home.defaults.home = params.appId; resolve({ returnValue: true });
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
const tvApps = process.env.HOMEPLUS_PREVIEW_NO_APPS ? [] : APPS.map(([id, title]) => ({
  id: ORIGIN && id === 'stremio' ? 'tv.stremioorigin.app' : id, title: ORIGIN && id === 'stremio' ? 'Stremio Origin' : title, /* (Stremio's picture) */
  version: '1.0', folderPath: assets, icon: `${id}.png`, iconColor: COLORS[id] || '',
  removable: !BUILT_IN.includes(id), systemApp: BUILT_IN.includes(id)
}));
/* Live TV, as the C3 lists it: not for a launcher's list of apps (the inputs' row has it) */
if (tvApps.length) tvApps.push({ id: 'com.webos.app.livetv', title: 'Live TV', visible: false, folderPath: assets, systemApp: true });
/* LG's home screen, as the C3 lists it: a native app, so Home+ finds no page of it to replace */
if (tvApps.length && !WEBOS4 && !process.env.HOMEPLUS_PREVIEW_REDIRECT && !tvApps.some((app) => app.id === STOCK_HOME))
  tvApps.push({ id: STOCK_HOME, title: 'Home', visible: false, folderPath: `/usr/palm/applications/${STOCK_HOME}`, systemApp: true });
// Test-only fake web LG Home (its mounts are stand-ins too: mountMocks, below)
if (process.env.HOMEPLUS_PREVIEW_REDIRECT) {
  const folder = path.join(assets, 'lg-home');
  fs.mkdirSync(folder, { recursive: true });
  fs.writeFileSync(path.join(folder, 'appinfo.json'), JSON.stringify({ type: 'web', main: 'index.html' }));
  fs.writeFileSync(path.join(folder, 'index.html'), 'LG Home');
  tvApps.push({ id: 'com.webos.app.home', folderPath: folder });
}

function shQuote(s) { return "'" + String(s).replace(/'/g, "'\\''") + "'"; }

// mount and umount for a redirect: commands that note what they're asked in <assets>/mount-calls, and never mount on
// this computer. The table of what's mounted is <assets>/mountinfo (binds an earlier run left, say), if a test writes one:
// an unmount takes the top one there away. While <assets>/fail-umount is there, unmounting fails.
function mountMocks() {
  const fakeMounts = path.join(assets, 'fake-mounts');
  const mountinfo = path.join(assets, 'mountinfo');
  const helper = path.join(assets, 'mock-mount-helper.js');
  const mountBin = path.join(assets, 'mock-mount');
  const umountBin = path.join(assets, 'mock-umount');
  fs.writeFileSync(fakeMounts, '');
  fs.writeFileSync(helper, [
    "'use strict';",
    "const fs = require('fs'), path = require('path');",
    'const assets = process.argv[2], cmd = process.argv[3], args = process.argv.slice(4);',
    "const mountinfo = path.join(assets, 'mountinfo');",
    "fs.appendFileSync(path.join(assets, 'mount-calls'), JSON.stringify({ cmd, args }) + '\\n');",
    "if (cmd === 'umount' && fs.existsSync(path.join(assets, 'fail-umount'))) {",
    "  process.stderr.write('simulated unmount failure\\n');",
    '  process.exit(1);',
    '}',
    "if (cmd === 'umount' && fs.existsSync(mountinfo)) {",
    "  const lines = fs.readFileSync(mountinfo, 'utf8').split('\\n');",
    "  const at = lines.map((l) => l.split(' ')[4]).lastIndexOf(args[0]);",
    "  if (at >= 0) fs.writeFileSync(mountinfo, lines.filter((l, i) => i !== at).join('\\n'));",
    '}'
  ].join('\n') + '\n');
  for (const [bin, cmd] of [[mountBin, 'mount'], [umountBin, 'umount']]) {
    fs.writeFileSync(bin, `#!/bin/sh\nexec ${shQuote(process.execPath)} ${shQuote(helper)} ${shQuote(assets)} ${cmd} "$@"\n`, { mode: 0o755 });
    fs.chmodSync(bin, 0o755);
  }
  return {
    HOMEPLUS_MOUNTS_FILE: fakeMounts,
    HOMEPLUS_MOUNTINFO_FILE: mountinfo,
    HOMEPLUS_MOUNT_BIN: mountBin,
    HOMEPLUS_UMOUNT_BIN: umountBin
  };
}

// The addresses outside that have no mock of their own: Stremio's API (the five shows), the pictures' servers, and the
// Homebrew Channel's release list (HOMEPLUS_PREVIEW_UPDATES: "ready", "checking" or "error"; without it, offline)
function startPreviewHttpServer() {
  const sendJson = (res, code, o) => {
    if (res.finished) return;
    res.writeHead(code, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify(o));
  };
  const srv = http.createServer((req, res) => {
    req.on('data', () => {});
    req.on('end', () => {
      const u = new URL(req.url, 'http://127.0.0.1');
      const p = u.pathname;
      if (p === '/updates/latest.json' || p.endsWith('/releases/latest.json')) {
        const mode = process.env.HOMEPLUS_PREVIEW_UPDATES || '';
        if (!mode) return sendJson(res, 503, { error: 'Update checks are offline in the default preview.' });
        if (mode === 'error') return sendJson(res, 503, { error: 'Preview release server unavailable' });
        const payload = { id: HOME_APP, manifest: { id: HOME_APP, version: '99.0.0' } };
        if (mode === 'checking') {
          addTimer(() => sendJson(res, 200, payload), 10000);
          return;
        }
        return sendJson(res, 200, payload);
      }
      if (p.endsWith('datastoreGet')) return sendJson(res, 200, { result: library });
      if (req.method === 'POST' || p.startsWith('/api/')) return sendJson(res, 200, { result: {} });
      if (/\/logo\//.test(p)) { res.writeHead(404); res.end(); return; }
      const m = /tt000000(\d)/.exec(p);
      const file = path.join(assets, `show${m ? m[1] : 0}.jpg`);
      addTimer(() => {
        if (res.finished) return;
        if (!fs.existsSync(file)) { res.writeHead(404); res.end(); return; }
        res.writeHead(200, { 'Content-Type': 'image/jpeg' });
        fs.createReadStream(file).pipe(res);
      }, IMG_MS);
    });
  });
  trackServer(srv, 0);
  return srv;
}

// The TV's luna bus, as src/luna_mock.c speaks to it: a line of JSON for each message, over a socket. The service sends
// "register" (its methods), "subscribe", "call", "cancel" and "reply", and "ready" once it has made the subscriptions it
// starts with; it gets "response" and "invoke" (someone called a method of its own). For tests:
// - HOMEPLUS_PREVIEW_LUNA_LOG: a file for every call, and every scripted answer, a JSON line each;
// - HOMEPLUS_PREVIEW_LUNA_SILENT: calls that match this regular expression are never answered.
//   HOMEPLUS_PREVIEW_LUNA_REFUSED: those are refused at once. HOMEPLUS_PREVIEW_LUNA_SLOW: "<regular expression>=<ms>", those
//   are answered that much later, with what was so when they came;
// - HOMEPLUS_PREVIEW_FOREGROUND: the app in front, said as soon as the service asks. HOMEPLUS_PREVIEW_LAUNCH_FRONT: an app
//   that opens comes to the front (a test can leave one by opening another). HOMEPLUS_PREVIEW_LAUNCH_REFUSED: one that
//   won't open;
// - HOMEPLUS_PREVIEW_SUBSCRIPTIONS: what subscriptions say and when, {"<method>": [[ms, payload], ...]}; the system UI
//   manager's are "systemUIManager/<method>". The ms count from when the service subscribed, or, for those it starts with,
//   from when it has made them all: a busy machine pausing it between two can't change which answer comes first;
// - HOMEPLUS_PREVIEW_LUNA_METHOD: this method of the service's is called with the JSON put in the file
//   HOMEPLUS_PREVIEW_LUNA_REQUEST, and its answer is in <that file>.response;
// - HOMEPLUS_PREVIEW_AUDIO_GUIDANCE: LG's own Audio Guidance, "on" or "off" ("off" refuses to speak, as
//   HOMEPLUS_PREVIEW_TTS_OFF does); HOMEPLUS_PREVIEW_AUDIO_GUIDANCE_FAIL: it can't be changed.
function startMockLunaServer() {
  let audioGuidance = process.env.HOMEPLUS_PREVIEW_AUDIO_GUIDANCE || '';
  const subs = new Map();
  const pendingInvokes = new Map();
  let frontSubId = null;
  let audioGuidanceSubId = null;
  let readyReceived = false;
  let pendingTogether = [];
  let nextReqId = 1;
  let lunaReqPoller = null;
  let activeSock = null;

  const send = (sock, msg) => {
    if (sock && !sock.destroyed && sock.writable) sock.write(JSON.stringify(msg) + '\n');
  };
  const emitSub = (sock, id, payload) => {
    if (subs.has(id)) send(sock, { op: 'response', id, payload });
  };
  const runScript = (sock, entries) => {
    const answers = entries.slice().sort((a, b) => a.ms - b.ms || a.n - b.n);
    const at = Date.now();
    for (const entry of answers) {
      addTimer(() => {
        if (!subs.has(entry.id)) return;
        if (process.env.HOMEPLUS_PREVIEW_LUNA_LOG) {
          fs.appendFileSync(process.env.HOMEPLUS_PREVIEW_LUNA_LOG, JSON.stringify({ uri: entry.uri, said: entry.payload, t: Date.now() }) + '\n');
        }
        emitSub(sock, entry.id, entry.payload);
      }, Math.max(0, at + entry.ms - Date.now()));
    }
  };
  const startLunaRequestPoller = (method) => {
    const file = process.env.HOMEPLUS_PREVIEW_LUNA_REQUEST;
    if (lunaReqPoller || !file) return;
    lunaReqPoller = addInterval(() => {
      if (!activeSock || activeSock.destroyed) return;
      let payload;
      try { payload = JSON.parse(fs.readFileSync(file, 'utf8')); } catch (e) { return; }
      try { fs.unlinkSync(file); } catch (e) { return; }
      const reqId = nextReqId++;
      pendingInvokes.set(reqId, (response) => {
        fs.writeFileSync(file + '.response.tmp', JSON.stringify(response));
        fs.renameSync(file + '.response.tmp', file + '.response');
      });
      send(activeSock, { op: 'invoke', reqId, method, sender: 'com.webos.lunasend-' + process.pid, payload });
    }, 25);
    if (lunaReqPoller.unref) lunaReqPoller.unref();
  };

  function handleMessage(sock, msg) {
    if (!msg || typeof msg !== 'object') return;
    if (msg.op === 'register') {
      const want = process.env.HOMEPLUS_PREVIEW_LUNA_METHOD;
      const methods = Array.isArray(msg.methods) ? msg.methods : (msg.method ? [msg.method] : []);
      if (want && methods.indexOf(want) >= 0) startLunaRequestPoller(want);
      return;
    }
    if (msg.op === 'reply') {
      const cb = pendingInvokes.get(msg.reqId);
      if (typeof cb === 'function') { pendingInvokes.delete(msg.reqId); cb(msg.payload); }
      return;
    }
    if (msg.op === 'cancel') {
      subs.delete(msg.id);
      if (frontSubId === msg.id) frontSubId = null;
      if (audioGuidanceSubId === msg.id) audioGuidanceSubId = null;
      return;
    }
    if (msg.op === 'ready') {
      readyReceived = true;
      if (pendingTogether.length) {
        const batch = pendingTogether;
        pendingTogether = [];
        runScript(sock, batch);
      }
      return;
    }
    if (msg.op === 'subscribe') {
      const id = msg.id, uri = String(msg.uri || ''), params = msg.params || {};
      const sysui = uri.startsWith('luna://com.webos.service.systemUIManager/');
      subs.set(id, { id, uri, params, sysui });
      const no = webos4Refusal(uri);
      if (no) {
        setImmediate(() => emitSub(sock, id, no));
        return;
      }
      if (!sysui && uri.endsWith('/getForegroundAppInfo')) {
        frontSubId = id;
        if (process.env.HOMEPLUS_PREVIEW_FOREGROUND) {
          setImmediate(() => emitSub(sock, id, { appId: process.env.HOMEPLUS_PREVIEW_FOREGROUND }));
        }
      }
      if (uri.endsWith('/getSystemSettings') && Array.isArray(params.keys) && params.keys.indexOf('audioGuidance') >= 0) {
        audioGuidanceSubId = id;
        if (audioGuidance) {
          setImmediate(() => emitSub(sock, id, { returnValue: true, settings: { audioGuidance: audioGuidance } }));
        }
        return;
      }
      const method = uri.slice(uri.lastIndexOf('/') + 1);
      const script = JSON.parse(process.env.HOMEPLUS_PREVIEW_SUBSCRIPTIONS || '{}')[sysui ? 'systemUIManager/' + method : method] || [];
      if (script.length) {
        const entries = script.map(([ms, payload], i) => ({ ms, uri, id, payload, n: pendingTogether.length + i }));
        if (readyReceived) runScript(sock, entries);
        else pendingTogether.push.apply(pendingTogether, entries);
        return;
      }
      if (uri.endsWith('/getSystemSettings')) { /* the TV's settings (its menu language), once */
        setImmediate(() => Promise.resolve(tvAnswer(uri, params)).then((payload) => { if (payload) emitSub(sock, id, payload); }).catch(() => {}));
      }
      return;
    }
    if (msg.op === 'call') {
      const id = msg.id, uri = String(msg.uri || ''), params = msg.params || {};
      const slow = /^(.*)=(\d+)$/.exec(process.env.HOMEPLUS_PREVIEW_LUNA_SLOW || '');
      const late = slow && new RegExp(slow[1]).test(uri) ? Number(slow[2]) : 0;
      const reply = (payload) => {
        if (late) addTimer(() => send(sock, { op: 'response', id, payload }), late);
        else send(sock, { op: 'response', id, payload });
      };
      if (process.env.HOMEPLUS_PREVIEW_LUNA_LOG) {
        fs.appendFileSync(process.env.HOMEPLUS_PREVIEW_LUNA_LOG, JSON.stringify({ uri, params, t: Date.now() }) + '\n');
      }
      if (process.env.HOMEPLUS_PREVIEW_LUNA_SILENT && new RegExp(process.env.HOMEPLUS_PREVIEW_LUNA_SILENT).test(uri)) return;
      if (process.env.HOMEPLUS_PREVIEW_LUNA_REFUSED && new RegExp(process.env.HOMEPLUS_PREVIEW_LUNA_REFUSED).test(uri))
        return reply({ returnValue: false, errorText: 'refused' });
      const no = webos4Refusal(uri);
      if (no) return reply(no);
      if (uri.endsWith('/setSystemSettings') && params.category === 'option' &&
          params.settings && typeof params.settings.audioGuidance === 'string') {
        if (process.env.HOMEPLUS_PREVIEW_AUDIO_GUIDANCE_FAIL) return reply({ returnValue: false, errorText: 'refused' });
        audioGuidance = params.settings.audioGuidance;
        if (audioGuidanceSubId !== null) {
          const val = audioGuidance, subId = audioGuidanceSubId;
          setImmediate(() => emitSub(sock, subId, { returnValue: true, settings: { audioGuidance: val } }));
        }
        return reply({ returnValue: true });
      }
      if (uri === 'luna://com.webos.service.tts/speak' && (process.env.HOMEPLUS_PREVIEW_TTS_OFF || audioGuidance === 'off')) {
        return reply({ returnValue: false, errorCode: '8101', errorText: 'Audio Guidance is off' });
      }
      const toFront = (appId) => {
        if (frontSubId === null) return;
        const subId = frontSubId;
        setImmediate(() => emitSub(sock, subId, { appId }));
      };
      const home = homeAnswer(uri, params, toFront);
      if (home && typeof home.then === 'function') {
        home.then(reply, (e) => reply({ returnValue: false, errorText: e ? e.message : 'error' }));
        return;
      }
      if (home) return reply(home);
      if (uri.endsWith('/launch')) {
        if (params.id && params.id === process.env.HOMEPLUS_PREVIEW_LAUNCH_REFUSED) return reply({ returnValue: false, errorText: 'refused' });
        if (process.env.HOMEPLUS_PREVIEW_LAUNCH_FRONT) toFront(params.id);
        return reply({ returnValue: true });
      }
      const fake = tvAnswer(uri, params);
      if (fake && typeof fake.then === 'function') {
        fake.then(reply, (e) => reply({ returnValue: false, errorText: e ? e.message : 'error' }));
        return;
      }
      if (fake) return reply(fake);
      reply({ returnValue: true, apps: tvApps });
    }
  }

  const srv = net.createServer((sock) => {
    activeSock = sock;
    sock.setEncoding('utf8');
    sock.setNoDelay(true); /* (webOS's bus isn't TCP, which would hold back an answer that follows another) */
    let buf = '';
    sock.on('data', (chunk) => {
      buf += chunk;
      for (;;) {
        const nl = buf.indexOf('\n');
        if (nl < 0) break;
        const line = buf.slice(0, nl).replace(/\r$/, '');
        buf = buf.slice(nl + 1);
        if (!line) continue;
        let msg = null;
        try { msg = JSON.parse(line); } catch (e) { continue; }
        handleMessage(sock, msg);
      }
    });
    sock.on('error', () => {});
    sock.on('close', () => {
      if (activeSock === sock) activeSock = null;
    });
  });
  trackServer(srv, 0);
  return srv;
}

const previewSrv = startPreviewHttpServer();
const lunaSrv = startMockLunaServer();
const mountEnv = process.env.HOMEPLUS_PREVIEW_REDIRECT ? mountMocks() : {};
let child = null;
let cleaned = false;
function cleanup() {
  if (cleaned) return;
  cleaned = true;
  activeTimers.forEach((t) => { clearTimeout(t); clearInterval(t); });
  activeTimers.clear();
  closers.forEach((fn) => fn());
}
function shutdown(sig) {
  if (child && child.exitCode === null && child.signalCode === null) {
    try { child.kill(sig); } catch (e) { /* exited */ }
    const force = setTimeout(() => {
      try { if (child && child.exitCode === null && child.signalCode === null) child.kill('SIGKILL'); } catch (e) { /* exited */ }
      cleanup();
      process.exit(0);
    }, 2000);
    if (force.unref) force.unref();
  } else {
    cleanup();
    process.exit(0);
  }
}
process.on('SIGTERM', () => shutdown('SIGTERM'));
process.on('SIGINT', () => shutdown('SIGINT'));

Promise.all(readyPromises).then(() => {
  const lunaPort = lunaSrv.address().port;
  const previewBase = `http://127.0.0.1:${previewSrv.address().port}`;
  const mode = process.env.HOMEPLUS_PREVIEW_UPDATES || '';
  const childEnv = Object.assign({}, process.env, mountEnv, {
    HOMEPLUS_LUNA_MOCK: `127.0.0.1:${lunaPort}`,
    HOMEPLUS_SERVICE_DIR: path.resolve(serviceDir),
    HOMEPLUS_MOCK_UID: process.env.HOMEPLUS_PREVIEW_UNROOTED ? '1000' : '0',
    HOMEPLUS_UPDATES_URL: `${previewBase}/updates/latest.json`,
    HOMEPLUS_UPDATES_STARTUP_MS: mode ? String(Number(process.env.HOMEPLUS_PREVIEW_UPDATE_STARTUP || 600000)) : '86400000'
  });
  if (process.env.HOMEPLUS_PREVIEW_OLD) childEnv.HOMEPLUS_SERVICE_ID = 'com.github.pmiraka.homeplus.service';
  if (!process.env.HOMEPLUS_PREVIEW_HTTPS) {
    childEnv.HOMEPLUS_PREVIEW_HTTPS = previewBase;
    childEnv.HOMEPLUS_STREMIO_API = `${previewBase}/api/`;
    childEnv.HOMEPLUS_TRAKT_API = previewBase;
  }
  child = spawn(SERVICE_BIN, [], { env: childEnv, stdio: 'inherit' });
  child.on('error', (err) => {
    process.stderr.write(`harness: failed to start ${SERVICE_BIN}: ${err.message}\n`);
    cleanup();
    process.exit(1);
  });
  child.on('exit', (code, signal) => {
    cleanup();
    process.exit(code !== null ? code : (signal ? 0 : 1));
  });
}).catch((err) => {
  process.stderr.write(`harness: startup failed: ${err.message}\n`);
  cleanup();
  process.exit(1);
});
