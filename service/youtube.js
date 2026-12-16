/* YouTube: new videos from the channels you subscribe to, in YouTube's Top Shelf.
 *
 * The row YouTube publishes for LG's home isn't the owner's (CLAUDE.md, Known TV quirks), and YouTube's API no
 * longer gives a home feed. It does give the owner's subscriptions, through the YouTube Data API v3 and an OAuth
 * client of the owner's own: a Google Cloud project with that API on, and a client of the type "TVs and Limited
 * Input devices", whose Client ID and secret are pasted on a phone (keys.js). Signing in is Google's device flow:
 * the TV shows a code to enter at google.com/device, so no password touches the TV, and Home+ asks only to read
 * (youtube.readonly).
 *
 * The list: the first MAX_CHANNELS subscriptions in YouTube's own order (asked again after 6 h), each one's newest
 * videos, newest first, without live and upcoming ones. A channel's videos come from its long-form list (UULF...,
 * what its Videos tab shows: no Shorts, no live streams). That list isn't documented, so a channel without one has
 * all its uploads (UU...) instead, less anything up to 3 minutes long, as a Short can be (and a channel whose lists
 * can't be read is passed over). A project may spend 10,000 units a day, and each channel costs one or two (its two
 * lists), so the list is fetched only when it's asked for, and again no sooner than DAILY_UNITS a day allows at what
 * the last one cost. It's kept in memory only.
 */
'use strict';

const { URLSearchParams } = require('url');
const { tr, tn } = require('./lang');
const { requestJSON } = require('./net');

const APP = 'youtube.leanback.v4';
const OAUTH = process.env.HOMEPLUS_GOOGLE_OAUTH || 'https://oauth2.googleapis.com';
const API = process.env.HOMEPLUS_YOUTUBE_API || 'https://www.googleapis.com/youtube/v3';
const SCOPE = 'https://www.googleapis.com/auth/youtube.readonly';
const CLIENT_ID = /^[\w.-]+\.apps\.googleusercontent\.com$/;
const CHANNEL = /^UC[\w-]{22}$/, VIDEO = /^[\w-]{11}$/;
const MAX_CHANNELS = 200, PER_CHANNEL = 3, MAX_ITEMS = 15, PARALLEL = 6;
const DAY_MS = 24 * 3600 * 1000, SUBS_MS = 6 * 3600 * 1000, FEED_MIN_MS = 30 * 60 * 1000, RETRY_MS = 10 * 60 * 1000;
const DAILY_UNITS = 7000; /* of the project's 10,000 */
const SHORT_S = 60, MAYBE_SHORT_S = 180; /* a Short is up to 3 minutes */
const UNREADABLE = ['playlistItemsNotAccessible', 'playlistOperationUnsupported']; /* a list's own refusals */
const FIRST_WAIT_MS = 5000, WARM_MS = 30 * 1000;

const form = (fields) => new URLSearchParams(fields).toString();

// Google's OAuth endpoints take a form and answer JSON
function oauth(path, fields) {
  return requestJSON('POST', OAUTH + path, { body: form(fields), timeout: 15000,
    headers: { 'Content-Type': 'application/x-www-form-urlencoded' } });
}

// resolves with what the promise gives, or with nothing once ms go by (the promise carries on)
function within(promise, ms) {
  let timer;
  return Promise.race([promise, new Promise((resolve) => { timer = setTimeout(resolve, ms); })])
    .then((v) => { clearTimeout(timer); return v; });
}

// "PT1H2M3S" in seconds; live and upcoming videos have "P0D"
function duration(iso) {
  const m = /^P(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)S)?)?$/.exec(String(iso || ''));
  return m ? ((Number(m[1] || 0) * 24 + Number(m[2] || 0)) * 60 + Number(m[3] || 0)) * 60 + Number(m[4] || 0) : 0;
}

// the biggest picture there is: maxres is 1280×720, the ones after it smaller (standard and high with black bars)
function picture(thumbnails) {
  const t = thumbnails || {};
  const best = ['maxres', 'standard', 'high', 'medium', 'default'].map((k) => t[k])
    .find((p) => p && typeof p.url === 'string' && /^https:\/\//.test(p.url));
  return best ? best.url : '';
}

// at most this many bytes of UTF-8, cut between characters (the launcher's buffers are bytes)
function fit(text, bytes) {
  const s = String(text || '').trim();
  if (Buffer.byteLength(s) <= bytes) return s;
  const chars = Array.from(s);
  let n = 0, used = Buffer.byteLength('…');
  while (n < chars.length && used + Buffer.byteLength(chars[n]) <= bytes) used += Buffer.byteLength(chars[n++]);
  return `${chars.slice(0, n).join('').trim()}…`;
}

// a description as a synopsis: its first lines that aren't links, hashtags or chapters (a line of hashtags: each
// word is one; looked at word by word, as one pattern over the line, /^(#\S+\s*)+$/, backtracks for ever on some)
const hashtags = (l) => l.split(/\s+/).every((w) => /^#\S/.test(w));
function blurb(description) {
  const lines = String(description || '').split('\n').map((l) => l.trim())
    .filter((l) => l && !/https?:\/\/|www\./i.test(l) && !hashtags(l) && !/^\(?\d{1,2}:\d{2}/.test(l));
  let out = '';
  for (const l of lines) {
    if (out && out.length + l.length > 300) break;
    out = out ? `${out} ${l}` : l;
  }
  return fit(out, 400);
}

function playTime(seconds) {
  const m = Math.max(1, Math.round(seconds / 60));
  return m < 60 ? tr('%d min', m) : m % 60 ? tr('%d hr %d min', Math.floor(m / 60), m % 60) : tr('%d hr', Math.floor(m / 60));
}

// English has a form for one and a form for more, each a text of its own; a translation gives both the form that's
// right for any number, as the language's file has no plural rules
const AGO = { minute: [tn('%d minute ago'), tn('%d minutes ago')], hour: [tn('%d hour ago'), tn('%d hours ago')],
  day: [tn('%d day ago'), tn('%d days ago')], week: [tn('%d week ago'), tn('%d weeks ago')],
  month: [tn('%d month ago'), tn('%d months ago')], year: [tn('%d year ago'), tn('%d years ago')] };

function age(ms) {
  const ago = (n, unit) => tr(AGO[unit][n === 1 ? 0 : 1], n);
  const min = Math.floor(Math.max(0, ms) / 60000), h = Math.floor(min / 60), d = Math.floor(h / 24);
  if (min < 1) return tr('Just now');
  if (min < 60) return ago(min, 'minute');
  if (h < 24) return ago(h, 'hour');
  if (d < 7) return ago(d, 'day');
  if (d < 31) return ago(Math.floor(d / 7), 'week');
  return d < 365 ? ago(Math.floor(d / 30), 'month') : ago(Math.floor(d / 365), 'year');
}

// fn on each, PARALLEL at a time; the first failure stops the rest from starting, and is thrown
async function each(list, fn) {
  const out = [];
  let next = 0, failed = null;
  const worker = async () => {
    while (!failed && next < list.length) {
      const i = next++;
      try { out[i] = await fn(list[i]); } catch (e) { failed = failed || e; }
    }
  };
  await Promise.all(Array.from({ length: Math.min(PARALLEL, list.length) }, worker));
  if (failed) throw failed;
  return out;
}

module.exports = function createYouTube({ readConfig, writeConfig, log, emit = () => {} }) {
  let pending = null; /* { code, url, device, expiresAt, interval }: a code on show */
  let pollTimer = null, error = '';
  let renewing = null; /* a new access token on its way */
  let signIn = 0; /* which sign-in it is: what comes after it's forgotten (a renewal, a list) isn't kept */
  let subs = { at: 0, ids: [] };
  let feed = { at: 0, videos: null, cost: 0 }; /* videos: [{ id, title, channel, description, seconds, at, picture }] */
  let fetching = null, failedAt = 0;

  const creds = () => {
    const cfg = readConfig();
    return { cfg, clientId: cfg.youtubeClientId || '', secret: cfg.youtubeClientSecret || '' };
  };

  function status() {
    const { cfg, clientId, secret } = creds();
    if (pending && Date.now() > pending.expiresAt) pending = null;
    return { configured: !!(clientId && secret), connected: !!cfg.youtubeAccess,
      pending: pending ? { code: pending.code, url: pending.url } : null, error };
  }

  // the sign-in and what came of it go (in cfg, to be written), and what's still on its way for it with them
  function forget(cfg) {
    signIn++;
    delete cfg.youtubeAccess;
    delete cfg.youtubeRefresh;
    delete cfg.youtubeExpires;
    subs = { at: 0, ids: [] };
    feed = { at: 0, videos: null, cost: 0 };
  }

  function setup(clientId, secret) {
    const id = String(clientId || '').trim(), s = String(secret || '').trim();
    if (!CLIENT_ID.test(id)) throw new Error(tn('That isn’t a Google OAuth Client ID: one ends in .apps.googleusercontent.com'));
    if (!s) throw new Error(tn('YouTube needs the client’s secret too'));
    const cfg = readConfig(), was = !!cfg.youtubeAccess;
    if (cfg.youtubeClientId !== id) forget(cfg); /* another client's sign-in is no good with this one */
    cfg.youtubeClientId = id;
    cfg.youtubeClientSecret = s;
    writeConfig(cfg);
    error = '';
    if (was && !cfg.youtubeAccess) emit('featured'); /* (its Top Shelf, without them) */
    return status();
  }

  function saveTokens(t) {
    const cfg = readConfig();
    cfg.youtubeAccess = t.access_token;
    if (t.refresh_token) cfg.youtubeRefresh = t.refresh_token;
    cfg.youtubeExpires = Date.now() + (Number(t.expires_in) || 3600) * 1000;
    writeConfig(cfg);
  }

  // why Google wouldn't start a sign-in, in words for the TV
  function refusal(r) {
    const j = r.json || {}, why = j.error || j.error_code || '';
    if (why === 'invalid_client') return tr('Google doesn’t know that client. It must be a “TVs and Limited Input devices” client');
    if (why === 'rate_limit_exceeded') return tr('Google has had too many sign-ins from this client. Try again later');
    if (why === 'invalid_scope' || why === 'unauthorized_client') return tr('That client can’t sign in on a TV. Make it a “TVs and Limited Input devices” client');
    return tr('Google didn’t start the sign-in (%s)', why || r.status);
  }

  async function startDevice() {
    const { clientId, secret } = creds();
    clearTimeout(pollTimer);
    pending = null;
    error = '';
    if (!clientId || !secret) {
      error = tr('YouTube isn’t set up: add its client on the keys page first');
      return status();
    }
    let r;
    try {
      r = await oauth('/device/code', { client_id: clientId, scope: SCOPE });
    } catch (e) {
      error = tr('Couldn’t reach Google: %s', e.message);
      log('youtube: Couldn’t reach Google:', e.message);
      return status();
    }
    const d = r.json || {};
    if (r.status !== 200 || !d.device_code || !d.user_code) {
      error = refusal(r);
      log('youtube: no code:', r.status, d.error || d.error_code || '');
      return status();
    }
    pending = { code: String(d.user_code), url: String(d.verification_url || 'https://www.google.com/device').replace(/^https?:\/\/(www\.)?/, ''),
      device: d.device_code, expiresAt: Date.now() + (Number(d.expires_in) || 1800) * 1000,
      interval: Number(d.interval) > 0 ? Number(d.interval) : 5 };
    log('youtube: sign-in code issued');
    poll(pending, clientId, secret);
    return status();
  }

  // asks Google whether the code was entered, every interval, until it was, or was turned down, or expired
  function poll(p, clientId, secret) {
    pollTimer = setTimeout(async () => {
      if (pending !== p) return; /* (another sign-in since) */
      if (Date.now() > p.expiresAt) { pending = null; return; }
      let r = null;
      try {
        r = await oauth('/token', { client_id: clientId, client_secret: secret, device_code: p.device,
          grant_type: 'urn:ietf:params:oauth:grant-type:device_code' });
      } catch (e) {
        log('youtube: poll error', e.message);
      }
      if (pending !== p) return;
      const j = (r && r.json) || {};
      if (r && r.status === 200 && j.access_token) {
        try {
          saveTokens(j);
        } catch (e) {
          log('youtube: save tokens error', e.message);
          pending = null;
          return;
        }
        pending = null;
        log('youtube: connected');
        refresh().catch(() => {}); /* its Top Shelf, now */
        return;
      }
      if (j.error === 'slow_down') p.interval += 5;
      else if (r && j.error !== 'authorization_pending') { /* turned down, expired, or the secret is wrong */
        pending = null;
        error = j.error === 'access_denied' ? tr('You said no on your phone, so YouTube isn’t connected')
          : j.error === 'invalid_client' ? tr('Google didn’t take the client’s secret. Paste it again on the keys page')
            : j.error === 'expired_token' || j.error === 'invalid_grant' ? '' : tr('Google stopped the sign-in (%s)', j.error || r.status);
        log('youtube: sign-in ended:', r.status, j.error || '');
        return;
      }
      poll(p, clientId, secret);
    }, p.interval * 1000);
  }

  // Google ended the sign-in (revoked on the account's page, a week in "Testing", six months unused): signed out
  function endedByGoogle(why) {
    const cfg = readConfig();
    forget(cfg);
    writeConfig(cfg);
    error = tr('Google ended the YouTube sign-in. Sign in again in Settings → Accounts');
    log('youtube: signed out by Google:', why);
    emit('featured');
  }

  function notSignedIn() {
    const e = new Error('YouTube isn’t signed in');
    e.status = 401;
    return e;
  }

  async function renew() {
    const { cfg, clientId, secret } = creds(), was = signIn;
    if (!cfg.youtubeRefresh) {
      endedByGoogle('no refresh token');
      throw notSignedIn();
    }
    const r = await oauth('/token', { client_id: clientId, client_secret: secret, refresh_token: cfg.youtubeRefresh, grant_type: 'refresh_token' });
    if (signIn !== was) throw notSignedIn(); /* signed out, or another client set, while Google answered: not kept */
    const j = r.json || {};
    if (r.status === 200 && j.access_token) {
      saveTokens(j);
      return j.access_token;
    }
    if (j.error === 'invalid_grant' || j.error === 'invalid_client' || j.error === 'unauthorized_client') {
      endedByGoogle(j.error);
      throw notSignedIn();
    }
    throw new Error(`Google didn’t renew the sign-in (${r.status} ${j.error || ''})`);
  }

  // an access token: the one there is, or a new one 5 minutes before it runs out (one request for every caller)
  async function token() {
    const cfg = readConfig();
    if (!cfg.youtubeAccess) throw notSignedIn();
    if (Date.now() < (cfg.youtubeExpires || 0) - 5 * 60 * 1000) return cfg.youtubeAccess;
    if (!renewing) renewing = renew().then((t) => { renewing = null; return t; }, (e) => { renewing = null; throw e; });
    return renewing;
  }

  // the Data API: its answer, or an error with its status and YouTube's reason
  async function api(name, params, again) {
    const used = await token();
    const r = await requestJSON('GET', `${API}/${name}?${form(params)}`, { timeout: 15000,
      headers: { Authorization: `Bearer ${used}` } });
    if (r.status === 200 && r.json) return r.json;
    if (r.status === 401 && !again) { /* turned down before its time: a new one (once), unless another request has one already */
      const cfg = readConfig();
      if (cfg.youtubeAccess === used) {
        cfg.youtubeExpires = 0;
        writeConfig(cfg);
      }
      return api(name, params, true);
    }
    const e = r.json && r.json.error, reason = e && Array.isArray(e.errors) && e.errors[0] ? e.errors[0].reason || '' : '';
    const err = new Error(`YouTube ${name}: ${r.status}${reason ? ` ${reason}` : ''}`);
    err.status = r.status;
    err.reason = reason;
    throw err;
  }

  async function subscriptions() {
    if (subs.at && Date.now() - subs.at < SUBS_MS) return { ids: subs.ids, cost: 0 };
    const ids = [], was = signIn;
    let page = '', cost = 0;
    do {
      const j = await api('subscriptions', Object.assign({ part: 'snippet', mine: 'true', maxResults: '50', order: 'relevance' },
        page ? { pageToken: page } : {}));
      cost++;
      for (const s of j.items || []) {
        const c = s && s.snippet && s.snippet.resourceId && s.snippet.resourceId.channelId;
        if (typeof c === 'string' && CHANNEL.test(c) && ids.indexOf(c) < 0) ids.push(c);
      }
      page = typeof j.nextPageToken === 'string' ? j.nextPageToken : '';
    } while (page && ids.length < MAX_CHANNELS);
    if (signIn !== was) throw notSignedIn(); /* (signed out while they came: not kept for the next sign-in) */
    subs = { at: Date.now(), ids: ids.slice(0, MAX_CHANNELS) };
    return { ids: subs.ids, cost };
  }

  // a channel's newest videos: from its long-form list, or all its uploads where it has none (or none it can read)
  async function channelVideos(channel) {
    let cost = 0;
    for (const [list, long] of [[`UULF${channel.slice(2)}`, true], [`UU${channel.slice(2)}`, false]]) {
      cost++;
      try {
        const j = await api('playlistItems', { part: 'contentDetails', playlistId: list, maxResults: String(PER_CHANNEL) });
        const items = (j.items || []).map((i) => i && i.contentDetails)
          .filter((c) => c && VIDEO.test(c.videoId || '') && Date.parse(c.videoPublishedAt) > 0);
        return { long, cost, items };
      } catch (e) {
        if (e.status !== 404 && UNREADABLE.indexOf(e.reason) < 0) throw e; /* (no such list, or one that can't be read) */
      }
    }
    return { long: true, cost, items: [] };
  }

  async function fetchFeed() {
    const s = await subscriptions();
    let cost = s.cost;
    const newest = new Map();
    for (const l of await each(s.ids, channelVideos)) {
      cost += l.cost;
      for (const c of l.items) if (!newest.has(c.videoId)) newest.set(c.videoId, { id: c.videoId, at: Date.parse(c.videoPublishedAt), long: l.long });
    }
    const candidates = Array.from(newest.values()).sort((a, b) => b.at - a.at).slice(0, 50);
    const videos = [];
    if (candidates.length) {
      const j = await api('videos', { part: 'snippet,contentDetails', id: candidates.map((c) => c.id).join(','), maxResults: '50' });
      cost++;
      const found = new Map((j.items || []).filter((v) => v && v.id).map((v) => [v.id, v]));
      for (const c of candidates) {
        const v = found.get(c.id), sn = v && v.snippet, cd = v && v.contentDetails;
        if (!sn || !cd || sn.liveBroadcastContent !== 'none') continue; /* (gone, live or upcoming) */
        const seconds = duration(cd.duration);
        if (seconds <= (c.long ? SHORT_S : MAYBE_SHORT_S)) continue;
        videos.push({ id: c.id, title: String(sn.title || ''), channel: String(sn.channelTitle || ''), description: String(sn.description || ''),
          seconds, at: c.at, picture: picture(sn.thumbnails) });
        if (videos.length >= MAX_ITEMS) break;
      }
    }
    return { videos, channels: s.ids.length, cost };
  }

  // how long a list is good for: no more than DAILY_UNITS a day, at what the last one cost
  const goodFor = () => Math.max(FEED_MIN_MS, Math.ceil(feed.cost * DAY_MS / DAILY_UNITS));

  // the list again (once at a time); a new one is announced, for the launcher to ask for it
  function refresh() {
    if (!fetching) {
      const was = signIn;
      fetching = (async () => {
        try {
          const f = await fetchFeed();
          if (signIn !== was) throw notSignedIn(); /* (as for its subscriptions) */
          const before = (feed.videos || []).map((v) => v.id).join();
          feed = { at: Date.now(), videos: f.videos, cost: f.cost };
          failedAt = 0;
          log(`youtube: ${f.videos.length} videos from ${f.channels} channels (${f.cost} units)`);
          if (f.videos.map((v) => v.id).join() !== before) emit('featured');
          return feed.videos;
        } catch (e) {
          failedAt = Date.now();
          log('youtube: list not updated:', e.message);
          throw e;
        } finally {
          fetching = null;
        }
      })();
    }
    return fetching;
  }

  // YouTube's Top Shelf: the newest videos from the owner's subscriptions, or null (not signed in, or none yet)
  async function featured(appId) {
    if (appId !== APP || !readConfig().youtubeAccess) return null;
    const resting = failedAt && Date.now() - failedAt < RETRY_MS;
    if (!resting && feed.videos && Date.now() - feed.at > goodFor()) refresh().catch(() => {}); /* this one now, the new one next */
    if (!resting && !feed.videos) await within(refresh().catch(() => null), FIRST_WAIT_MS);
    if (!feed.videos || !feed.videos.length || !readConfig().youtubeAccess) return null;
    const now = Date.now();
    return { kind: 'subscriptions', provider: '', items: feed.videos.map((v) => ({
      id: `yt:${v.id}`, name: fit(v.title, 190), type: '', genre: fit(v.channel, 60), year: 0, rating: 0,
      overview: blurb(v.description), note: `${playTime(v.seconds)}  ·  ${age(now - v.at)}`, background: v.picture, logo: ''
    })) };
  }

  // the content ID that opens a video of the list in YouTube (as LG's home opens one), for its Top Shelf's id
  function contentId(appId, id) {
    const m = /^yt:([\w-]{11})$/.exec(typeof id === 'string' ? id : '');
    return appId === APP && m ? `v=${m[1]}` : null;
  }

  // signs out here, and asks Google to end Home+'s access too
  function disconnect() {
    const cfg = readConfig(), grant = cfg.youtubeRefresh || cfg.youtubeAccess;
    forget(cfg);
    writeConfig(cfg);
    clearTimeout(pollTimer);
    pending = null;
    error = '';
    if (grant) {
      emit('featured'); /* its Top Shelf, without them */
      oauth('/revoke', { token: grant }).then((r) => log('youtube: signed out', r.status === 200 ? '(access revoked)' : `(revoke: ${r.status})`),
        (e) => log('youtube: signed out (revoke failed:', `${e.message})`));
    }
    return status();
  }

  // the list ready before its Top Shelf is first asked for
  function start() {
    if (readConfig().youtubeAccess) setTimeout(() => refresh().catch(() => {}), WARM_MS);
  }

  return { status, setup, startDevice, disconnect, featured, contentId, start };
};

Object.assign(module.exports, { duration, age, playTime, blurb, fit });
