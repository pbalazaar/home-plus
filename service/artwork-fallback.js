/* Keyless HD backdrop fallback for recommendation cards whose app only supplies
 * small thumbnails (such as Netflix's ~380x215 cards) when TMDB has no key or
 * no match. Uses TVmaze for series (official, keyless, carries channel & weight)
 * and Stremio's Cinemeta + MetaHub for movies. Only a backdrop URL is returned;
 * never text metadata, and the service's image proxy falls back to LG's
 * supplied thumbnail if the backdrop cannot be fetched. */
'use strict';

const { requestJSON } = require('./net');
const { sortStable } = require('./sort');

const TVMAZE = process.env.HOMEPLUS_TVMAZE !== undefined ? process.env.HOMEPLUS_TVMAZE : 'https://api.tvmaze.com';
const CINEMETA = process.env.HOMEPLUS_CINEMETA !== undefined ? process.env.HOMEPLUS_CINEMETA : 'https://v3-cinemeta.strem.io';
const METAHUB = process.env.HOMEPLUS_METAHUB || 'https://images.metahub.space';
const LIST_MS = 12 * 3600 * 1000;
const RETRY_MS = 5 * 60 * 1000;
const TIMEOUT_MS = 2000;
const CACHE_MAX = Math.max(1, Number(process.env.HOMEPLUS_ARTWORK_CACHE_MAX) || 512);

function norm(s) {
  return String(s || '').toLowerCase().replace(/\+/g, 'plus').replace(/[^a-z0-9]+/g, '');
}

function cleanTitle(input) {
  let title = String(input || '').trim();
  const dated = /\s+\(((?:19|20)\d{2})\)$/.exec(title);
  if (dated) title = title.slice(0, -dated[0].length).trim();
  title = title
    .replace(/\s*\((?:Season|Stagione|Staffel|Saison|Temporada|Seizoen|Sezon|Säsong|Évad)\s+\d+\)$/i, '')
    .replace(/\s*[-:|]\s*(?:Season|Stagione|Staffel|Saison|Temporada|Seizoen|Sezon|Säsong|Évad)\s+\d+$/i, '')
    .replace(/\s*[-:|]\s*(?:Limited Series|Miniserie|Miniseries|Part\s+\d+|Parte\s+\d+|Teil\s+\d+|Partie\s+\d+)$/i, '')
    .trim();
  return { title, strictYear: dated ? Number(dated[1]) : 0 };
}

function yearOf(s) {
  const m = /^((?:19|20)\d{2})/.exec(String(s || '').trim());
  return m ? Number(m[1]) : 0;
}

function channelMatches(show, providerTitle) {
  const p = norm(providerTitle);
  if (p.length < 3 || !show) return false;
  const names = [show.webChannel && show.webChannel.name, show.network && show.network.name].map(norm).filter(Boolean);
  return names.some((c) => c === p || c === `${p}plus` || (p.length >= 4 && (c.endsWith(p) || p.endsWith(c))));
}

function bestTvmazeBackground(images) {
  if (!Array.isArray(images)) return '';
  const bgs = images.filter((img) => {
    const orig = img && img.type === 'background' && img.resolutions && img.resolutions.original;
    return orig && typeof orig.url === 'string' && /^https?:\/\//.test(orig.url) &&
      Number(orig.width) >= 960 && Number(orig.height) >= 540 && Number(orig.width) > Number(orig.height);
  });
  if (!bgs.length) return '';
  const area = (img) => Number(img.resolutions.original.width) * Number(img.resolutions.original.height);
  const cap = 1920 * 1080;
  sortStable(bgs, (a, b) => (b.main ? 1 : 0) - (a.main ? 1 : 0) ||
    Math.min(area(b), cap) - Math.min(area(a), cap) || area(b) - area(a));
  return bgs[0].resolutions.original.url;
}

module.exports = function createArtworkFallback({ log = () => {} } = {}) {
  const cache = new Map(); // key -> { until, url }
  const building = new Map();

  async function fromTvmaze(title, titleKey, providerTitle, year, strictYear) {
    if (!TVMAZE) return { url: '', sawExact: false };
    const r = await requestJSON('GET', `${TVMAZE}/search/shows?q=${encodeURIComponent(title)}`, { timeout: TIMEOUT_MS });
    if (r.status !== 200 || !Array.isArray(r.json)) throw new Error(`TVmaze search failed (${r.status})`);
    let matches = r.json.map((x) => x && x.show).filter((s) => s && norm(s.name) === titleKey &&
      (!strictYear || yearOf(s.premiered) === strictYear));
    if (year && matches.length > 1) {
      const sameYear = matches.filter((s) => yearOf(s.premiered) === year);
      if (sameYear.length) matches = sameYear;
    }
    if (!matches.length) return { url: '', sawExact: false };
    const sawExact = matches.some((s) => (Number(s.weight) || 0) >= 30);
    sortStable(matches, (a, b) => (Number(b.weight) || 0) - (Number(a.weight) || 0));
    let picked = null;
    if (providerTitle) {
      const onChannel = matches.filter((s) => channelMatches(s, providerTitle));
      if (onChannel.length === 1 || (onChannel.length > 1 && (Number(onChannel[0].weight) || 0) >= (Number(onChannel[1].weight) || 0) + 15)) {
        picked = onChannel[0];
      }
    }
    if (!picked) {
      if (matches.length === 1 && (Number(matches[0].weight) || 0) >= 50) picked = matches[0];
      else if (matches.length > 1 && (Number(matches[0].weight) || 0) >= 80 &&
        (Number(matches[0].weight) || 0) >= (Number(matches[1].weight) || 0) + 20) picked = matches[0];
    }
    if (!picked) return { url: '', sawExact };
    const imgs = await requestJSON('GET', `${TVMAZE}/shows/${picked.id}/images`, { timeout: TIMEOUT_MS });
    if (imgs.status === 200) {
      const bg = bestTvmazeBackground(imgs.json);
      if (bg) return { url: bg, sawExact };
    }
    const imdb = picked.externals && typeof picked.externals.imdb === 'string' && /^tt\d+$/.test(picked.externals.imdb)
      ? picked.externals.imdb : '';
    return { url: imdb ? `${METAHUB}/background/large/${imdb}/img` : '', sawExact };
  }

  async function fromCinemetaMovie(title, titleKey, year, strictYear) {
    if (!CINEMETA) return '';
    const q = encodeURIComponent(title);
    const movieRes = await requestJSON('GET', `${CINEMETA}/catalog/movie/top/search=${q}.json`, { timeout: TIMEOUT_MS });
    if (movieRes.status !== 200 || !movieRes.json || !Array.isArray(movieRes.json.metas)) {
      throw new Error(`Cinemeta search failed (${movieRes.status})`);
    }
    let exact = movieRes.json.metas.filter((m) => m && norm(m.name) === titleKey && /^tt\d+$/.test(m.id || '') &&
      (!strictYear || yearOf(m.releaseInfo) === strictYear));
    if (year && exact.length > 1) {
      const sameYear = exact.filter((m) => yearOf(m.releaseInfo) === year);
      if (sameYear.length) exact = sameYear;
    }
    const top = exact.find((m) => yearOf(m.releaseInfo) > 0);
    return top ? `${METAHUB}/background/large/${top.id}/img` : '';
  }

  async function find(input, providerTitle = '', hintYear = 0) {
    const { title, strictYear } = cleanTitle(input);
    const titleKey = norm(title);
    if (titleKey.length < 2 || (!TVMAZE && !CINEMETA)) return '';
    const year = strictYear ? 0 : (Number.isInteger(hintYear) && hintYear >= 1900 && hintYear <= 2100 ? hintYear : 0);
    const cacheId = `${norm(providerTitle)}:${titleKey}:${strictYear}:${year}`;
    const kept = cache.get(cacheId);
    if (kept && Date.now() < kept.until) {
      cache.delete(cacheId);
      cache.set(cacheId, kept);
      return kept.url;
    }
    if (!building.has(cacheId)) {
      building.set(cacheId, (async () => {
        let failed = false, sawSeries = false;
        try {
          const tv = await fromTvmaze(title, titleKey, providerTitle, year, strictYear);
          if (tv.url) return { url: tv.url, failed: false };
          sawSeries = tv.sawExact;
        } catch (e) {
          failed = true;
          log('artwork-fallback: TVmaze', e.message);
        }
        if (!sawSeries || strictYear) {
          try {
            const mv = await fromCinemetaMovie(title, titleKey, year, strictYear);
            if (mv) return { url: mv, failed: false };
          } catch (e) {
            failed = true;
            log('artwork-fallback: Cinemeta', e.message);
          }
        }
        return { url: '', failed };
      })().then(({ url, failed }) => {
        const entry = { until: Date.now() + (failed && !url ? RETRY_MS : LIST_MS), url: url || (kept ? kept.url : '') };
        if (cache.has(cacheId)) cache.delete(cacheId);
        cache.set(cacheId, entry);
        while (cache.size > CACHE_MAX) cache.delete(cache.keys().next().value);
        building.delete(cacheId);
        return entry.url;
      }));
    }
    return building.get(cacheId);
  }

  return { find };
};
