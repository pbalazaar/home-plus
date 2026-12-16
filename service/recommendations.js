/* Titles published by installed streaming apps for LG Home. Their content IDs
 * belong to those apps, unlike TMDB IDs, and can open a title directly. */
'use strict';

const crypto = require('crypto');
const { URL } = require('url');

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

function imageDims(img) {
  if (!img || typeof img !== 'object') return { w: 0, h: 0, area: 0 };
  const w = Number(img.width) || 0, h = Number(img.height) || 0;
  return w > 0 && h > 0 ? { w, h, area: w * h } : { w: 0, h: 0, area: 0 };
}

// LG Home cards supply a small thumbnail in image (~390x219) and a higher-resolution
// asset in image_4k (~960x540+); prefer the largest known size, defaulting to image_4k.
function cardImageInfo(c) {
  const choices = [
    { img: c.image_4k, is4k: true },
    { img: c.image, is4k: false }
  ].map(({ img, is4k }) => Object.assign({ url: imageUrl(img), is4k }, imageDims(img)))
    .filter((x) => x.url);
  if (!choices.length) return { url: '', small: false };
  const picked = choices.length > 1 && choices[0].area > 0 && choices[1].area > 0 && choices[1].area > choices[0].area
    ? choices[1] : choices[0];
  const small = picked.area > 0 ? (picked.w < 960 || picked.h < 540) : !picked.is4k;
  return { url: picked.url, small };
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

function escapeRegex(s) {
  return String(s || '').replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

function lgProxyBackdrop(appId, url) {
  if (!/^[A-Za-z0-9._-]+$/.test(appId || '') || appId.includes('..')) return '';
  return resizedBackdrop(url, /^https?:\/\/eic\.imagesvc\.lgtvcommon\.com$/,
    new RegExp(`^\\/homeprv\\/${escapeRegex(appId)}\\/`), 'h', 1080);
}

function joynBackdrop(url, thumbnail) {
  // LG can return a larger JPEG, but Joyn's own rendition of the same thumbnail keeps more detail.
  const lg = lgProxyBackdrop('joyn', url);
  if (!lg && url !== thumbnail) return '';
  const source = /^(https:\/\/img\.joyn\.de\/ingest\/[\w-]+\/[\w-]+\.(?:jpe?g|png)\/)profile:nextgen-[a-z0-9]+-livestill-([1-9]\d{0,3})x[1-9]\d{0,3}$/.exec(thumbnail);
  return source && Number(source[2]) < 1920 ? source[1] + 'profile:nextgen-web-primarycut-1920x1080' : lg;
}

function appleTvBackdrop(url) {
  const m = /^(https:\/\/is[1-9]\d*-ssl\.mzstatic\.com\/image\/thumb\/[^?#]+\/)([1-9]\d{0,3})x([1-9]\d{0,3})(\.(?:jpe?g|png|webp))$/.exec(url);
  if (!m) return '';
  const w = Number(m[2]), h = Number(m[3]);
  if (w >= 1920 || Math.abs(w / h - 16 / 9) > 0.05) return '';
  return `${m[1]}1920x1080${m[4]}`;
}

function youtubeBackdrop(url, thumbnail) {
  const src = /^https:\/\/i\.ytimg\.com\/vi\/([\w-]{11})\/(?:hq|mq|sd)?default\.jpg(?:[?#]|$)/.exec(thumbnail) ||
    /^https:\/\/i\.ytimg\.com\/vi\/([\w-]{11})\/(?:hq|mq|sd)?default\.jpg(?:[?#]|$)/.exec(url);
  if (src) return `https://i.ytimg.com/vi/${src[1]}/maxresdefault.jpg`;
  return lgProxyBackdrop('youtube.leanback.v4', url);
}

function largerBackdrop(appId, url, thumbnail) {
  switch (appId) {
    case 'amazon': return primeBackdrop(url);
    case 'joyn': return joynBackdrop(url, thumbnail);
    case 'com.disney.disneyplus-prod': return resizedBackdrop(url, /^https:\/\/disney\.images\.edge\.bamgrid\.com$/,
      /^\/ripcut-delivery\/v1\/disney\/disco\/general\/[^/]+\/(?:scale|compose)$/, 'width', 1920);
    case 'com.apple.appletv': return appleTvBackdrop(url);
    case 'youtube.leanback.v4': return youtubeBackdrop(url, thumbnail);
    default: return lgProxyBackdrop(appId, url);
  }
}

function lookupTitle(c) {
  const cat = c && c.catalog;
  const title = cat && typeof cat.title === 'string' && cat.title.trim() ? cat.title.trim() : c.titleText;
  const year = cat && Number.isInteger(cat.release_year) && cat.release_year >= 1900 && cat.release_year <= 2100 &&
    !(Number(cat.season_number) > 1) ? cat.release_year : 0;
  return { title, year };
}

function within(promise, timeout, fallback) {
  let timer;
  return Promise.race([promise, new Promise((resolve) => { timer = setTimeout(() => resolve(fallback), timeout); })])
    .then((value) => { clearTimeout(timer); return value; }, (error) => { clearTimeout(timer); throw error; });
}

module.exports = function createRecommendations({ luna, tmdb, artworkFallback, log }) {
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
      const q = lookupTitle(c);
      const info = detailsEnabled ? await within(
        q.year ? tmdb.detailsByTitle(q.title, appTitle, q.year) : tmdb.detailsByTitle(q.title, appTitle),
        DETAIL_WAIT_MS, null
      ) : null;
      const chosen = cardImageInfo(c);
      const picture = chosen.url;
      const tmdbArt = info && info.background;
      const larger = tmdbArt ? '' : largerBackdrop(appId, picture, imageUrl(c.image));
      const fallbackArt = !tmdbArt && !larger && detailsEnabled && chosen.small && artworkFallback
        ? await within(artworkFallback.find(q.title, appTitle, q.year), DETAIL_WAIT_MS, '') : '';
      const best = tmdbArt || larger || fallbackArt;
      const artwork = { background: best || picture };
      if (!tmdbArt && best) artwork.backgroundFallback = picture;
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

  return { featured, launch, open };
};
