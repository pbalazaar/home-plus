/* Titles published by installed streaming apps for LG Home. Their content IDs
 * belong to those apps, unlike TMDB IDs, and can open a title directly. */
'use strict';

const crypto = require('crypto');
const https = require('https');
const { URL, URLSearchParams } = require('url');
const { requestOptions } = require('./net');

const APPMGR = 'luna://com.webos.applicationManager';
const CONTENTS = 'luna://com.webos.service.applicationmanager/getAllContents';
const MAX_ITEMS = 10;
const ROWS_MS = 60 * 1000;
const METHOD_WAIT_MS = 2500;
const DETAIL_WAIT_MS = 3000;

function imageUrl(img) {
  if (!img) return '';
  return typeof img === 'string' ? img.trim() : typeof img.url === 'string' ? img.url.trim() : '';
}

function imageArea(img) {
  if (!img || typeof img !== 'object') return 0;
  const w = Number(img.width) || 0, h = Number(img.height) || 0;
  return w > 0 && h > 0 ? w * h : 0;
}

// LG Home cards supply a small thumbnail in image (~390x219) and a higher-resolution
// asset in image_4k (~960x540+); prefer the largest known size, defaulting to image_4k.
function cardImage(c) {
  const choices = [c.image_4k, c.image]
    .map((img) => ({ url: imageUrl(img), area: imageArea(img) }))
    .filter((x) => x.url);
  if (!choices.length) return '';
  if (choices.length > 1 && choices[0].area > 0 && choices[1].area > 0) {
    return choices[1].area > choices[0].area ? choices[1].url : choices[0].url;
  }
  return choices[0].url;
}

// Prime Video puts its resize after any crops, overlays and format directives.
// Ask that CDN for a larger rendition of the same image, keeping LG's URL as a fallback.
function primeBackdrop(url) {
  const rendition = /^(https:\/\/(?:m\.media-amazon\.com|images(?:-[a-z]{2})?\.ssl-images-amazon\.com)\/images\/S\/(?:pv-target-images|le-target-images-prod)\/[^?#]+\._UR)([1-9]\d{0,3}),([1-9]\d{0,3})(_\.(?:png|jpg))$/.exec(url);
  if (!rendition || Number(rendition[2]) >= 1920 || rendition[2] * 9 !== rendition[3] * 16) return '';
  return `${rendition[1]}1920,1080${rendition[4]}`;
}

function resizedBackdrop(url, origin, path, dimension, size) {
  let u;
  try { u = new URL(url); } catch (e) { return ''; }
  if (!origin.test(u.origin) || u.username || u.password || !path.test(u.pathname)) return '';
  const values = u.searchParams.getAll(dimension);
  if (values.length !== 1 || !/^[1-9]\d{0,3}$/.test(values[0]) || Number(values[0]) >= size) return '';
  // Keep the other query parameters verbatim, including Disney’s composition label.
  const query = u.search.replace(new RegExp(`([?&]${dimension}=)${values[0]}(?=&|$)`), (_, prefix) => prefix + size);
  if (query === u.search) return '';
  u.search = query;
  return u.href;
}

function joynBackdrop(url, thumbnail) {
  // LG can return a larger JPEG, but Joyn’s own rendition of the same thumbnail keeps more detail.
  const lg = resizedBackdrop(url, /^https?:\/\/eic\.imagesvc\.lgtvcommon\.com$/, /^\/homeprv\/joyn\//, 'h', 1080);
  if (!lg && url !== thumbnail) return '';
  const source = /^(https:\/\/img\.joyn\.de\/ingest\/[\w-]+\/[\w-]+\.(?:jpe?g|png)\/)profile:nextgen-[a-z0-9]+-livestill-([1-9]\d{0,3})x[1-9]\d{0,3}$/.exec(thumbnail);
  return source && Number(source[2]) < 1920 ? source[1] + 'profile:nextgen-web-primarycut-1920x1080' : lg;
}

function largerBackdrop(appId, url, thumbnail) {
  switch (appId) {
    case 'amazon': return primeBackdrop(url);
    case 'joyn': return joynBackdrop(url, thumbnail);
    case 'com.disney.disneyplus-prod': return resizedBackdrop(url, /^https:\/\/disney\.images\.edge\.bamgrid\.com$/,
      /^\/ripcut-delivery\/v1\/disney\/disco\/general\/[^/]+\/(?:scale|compose)$/, 'width', 1920);
    default: return '';
  }
}

const NETFLIX = 'https://www.netflix.com';
const NETFLIX_TITLE = /^[1-9]\d{5,9}$/;
const NETFLIX_HEAD_LIMIT = 32 * 1024;

function netflixImage(head) {
  for (const tag of head.match(/<meta\b[^>]*>/gi) || []) {
    if (!/\sproperty\s*=\s*(["'])og:image\1/i.test(tag)) continue;
    const content = /\scontent\s*=\s*(["'])(.*?)\1/i.exec(tag);
    if (!content) continue;
    try {
      const u = new URL(content[2].replace(/&amp;/gi, '&'));
      if (u.protocol === 'https:' && u.hostname.endsWith('.nflxso.net') && !u.username && !u.password && !u.port) return u.href;
    } catch (e) { /* the title page has no usable image */ }
  }
  return '';
}

// Netflix's public title page has a landscape preview in its head. Use the catalogue ID
// alone: LG's launch payload can also contain profile data and expiring parameters.
function netflixBackdrop(id) {
  if (!NETFLIX_TITLE.test(id)) return Promise.resolve('');
  const deadline = Date.now() + 3500;
  const titlePath = `/title/${id}`;
  function readHead(path, redirects) {
    return new Promise((resolve) => {
      function finish(result) {
        clearTimeout(timer);
        resolve(result);
      }
      const url = new URL(path, NETFLIX);
      const req = https.get(requestOptions(url, { headers: { Accept: 'text/html' } }), (res) => {
        res.on('error', () => finish(''));
        res.on('close', () => finish(''));
        if (res.statusCode >= 300 && res.statusCode < 400 && res.headers.location && redirects < 2) {
          try {
            const next = new URL(res.headers.location, url);
            if (next.origin === NETFLIX && next.pathname.replace(/^\/[a-z]{2}(?:-[a-z]{2})?(?=\/title\/)/i, '') === titlePath) {
              finish(readHead(next.pathname, redirects + 1));
              return res.destroy();
            }
          } catch (e) { /* malformed redirect */ }
        }
        if (res.statusCode !== 200) { finish(''); return res.destroy(); }
        let head = '';
        res.setEncoding('utf8');
        res.on('data', (chunk) => {
          head += chunk.slice(0, NETFLIX_HEAD_LIMIT - head.length);
          const image = netflixImage(head);
          if (image || /<\/head\s*>/i.test(head) || head.length === NETFLIX_HEAD_LIMIT) {
            finish(image);
            res.destroy();
          }
        });
        res.on('end', () => finish(''));
      });
      const timer = setTimeout(() => req.destroy(new Error('Netflix title page timed out')), Math.max(0, deadline - Date.now()));
      req.on('error', () => finish(''));
    });
  }
  return readHead(titlePath, 0);
}

function within(promise, timeout, fallback) {
  let timer;
  return Promise.race([promise, new Promise((resolve) => { timer = setTimeout(() => resolve(fallback), timeout); })])
    .then((value) => { clearTimeout(timer); return value; }, (error) => { clearTimeout(timer); throw error; });
}

module.exports = function createRecommendations({ luna, tmdb, log }) {
  const supported = new Map();
  let cachedRows = { at: 0, all: [] };
  let rowsBuilding = null;

  async function rows(fresh = false) {
    if (!fresh && cachedRows.at && Date.now() - cachedRows.at < ROWS_MS) return cachedRows.all;
    if (!rowsBuilding) {
      rowsBuilding = (async () => {
        const r = await within(luna(CONTENTS, {}), METHOD_WAIT_MS, null);
        const available = r && r.returnValue !== false && Array.isArray(r.allContents);
        const all = available ? r.allContents : [];
        if (!available) log('recommendations: app recommendations unavailable');
        cachedRows = { at: Date.now(), all };
        return all;
      })();
    }
    try { return await rowsBuilding; } finally { rowsBuilding = null; }
  }

  async function canOpen(appId) {
    const old = supported.get(appId);
    if (old && Date.now() - old.at < (old.value ? 3600 * 1000 : ROWS_MS)) return old.value;
    const r = await within(luna(`${APPMGR}/getAppInfo`, { id: appId }), METHOD_WAIT_MS, null);
    let value = false;
    try { value = JSON.parse(((r || {}).appInfo || {}).deeplinkingParams).contentTarget === '$CONTENTID'; } catch (e) { /* no title link */ }
    supported.set(appId, { at: Date.now(), value });
    return value;
  }

  function cards(all, appId) {
    const row = all.find((r) => r.launchPointId === `${appId}_default`);
    if (!row || !Array.isArray(row.contents)) return [];
    return row.contents.filter((c) => c && c.type === 'content' && typeof c.titleText === 'string' && c.titleText.trim() &&
      c.onClick && c.onClick.targetAppId === appId && typeof c.onClick.contentId === 'string' && c.onClick.contentId);
  }

  function itemId(appId, title) {
    return `rec:${crypto.createHash('sha1').update(`${appId}\n${title}`).digest('hex')}`;
  }

  async function featured(appId, appTitle, detailsEnabled = true) {
    const all = await rows();
    const list = cards(all, appId);
    if (!list.length || !(await canOpen(appId))) return null;
    const links = new Map();
    const items = list.filter((c) => {
      const id = itemId(appId, c.titleText);
      if (links.has(id)) { links.get(id).add(c.onClick.contentId); return false; }
      links.set(id, new Set([c.onClick.contentId]));
      return true;
    }).slice(0, MAX_ITEMS);
    return { kind: 'recommendations', provider: '', items: await Promise.all(items.map(async (c) => {
      const id = itemId(appId, c.titleText);
      const info = detailsEnabled ? await within(tmdb.detailsByTitle(c.titleText, appTitle), DETAIL_WAIT_MS, null) : null;
      const picture = cardImage(c);
      const tmdbArt = info && info.background;
      const larger = tmdbArt ? '' : largerBackdrop(appId, picture, imageUrl(c.image));
      const artwork = { background: tmdbArt || larger || picture };
      if (larger) artwork.backgroundFallback = picture;
      if (appId === 'netflix' && !tmdbArt && (!picture ||
          (picture !== imageUrl(c.image_4k) && (Number(c.image.width) || 0) < 960))) {
        const ids = new URLSearchParams(c.onClick.contentId).getAll('m');
        if (ids.length === 1 && NETFLIX_TITLE.test(ids[0])) artwork.netflixTitleId = ids[0];
      }
      return Object.assign({
        // Namesakes open the app: a refreshed link cannot identify which title was shown.
        id: links.get(id).size === 1 ? id : id.replace('rec:', 'app:'),
        name: c.titleText, type: '', genre: '', year: 0, rating: 0, overview: '',
        background: picture, logo: ''
      }, info || {}, artwork);
    })) };
  }

  async function launch(appId, id) {
    if (typeof id !== 'string' || !/^rec:[0-9a-f]{40}$/.exec(id) || !(await canOpen(appId))) return null;
    const matches = cards(await rows(true), appId).filter((c) => itemId(appId, c.titleText) === id);
    const card = matches[0];
    if (!card || matches.some((c) => c.onClick.contentId !== card.onClick.contentId)) return null;
    return open(appId, card.onClick.contentId);
  }

  // opens a title in its app by the app's own content ID, as LG's home does (null: the app can't be sent to one)
  async function open(appId, contentId) {
    if (!(await canOpen(appId))) return null;
    return luna(`${APPMGR}/launch`, { id: appId, replaceParams: { deeplinkingParams: { target: '$CONTENTID', value: contentId } } });
  }

  return { featured, launch, open, netflixBackdrop };
};
