/* Plex: Continue Watching from your Plex Media Server.
 *
 * Sign-in is Plex's PIN: the TV shows a 4-character code you enter at
 * plex.tv/link while signed in to Plex, and Home+ gets a token for your
 * account. It then picks your server (one you own first), trying its local
 * address before remote ones; relay is the last resort. The row is the
 * server's Continue Watching hub (On Deck on older servers).
 */
'use strict';

const crypto = require('crypto');
const { URL } = require('url');
const { tr } = require('./lang');
const { requestJSON, onThisTV } = require('./net');
const { sortStable } = require('./sort');

// The preview harness points these at a mock; on the TV they're Plex's.
const PLEX_TV = process.env.HOMEPLUS_PLEX_TV || 'https://plex.tv';
const PLEX_CLIENTS = process.env.HOMEPLUS_PLEX_CLIENTS || 'https://clients.plex.tv';
const ALLOW_LOOPBACK = !!process.env.HOMEPLUS_PLEX_CLIENTS && !process.env.HOMEPLUS_PLEX_STRICT;

function validServerUri(uri) {
  let u;
  try { u = new URL(uri); } catch (e) { return false; }
  if (u.protocol !== 'http:' && u.protocol !== 'https:') return false;
  return ALLOW_LOOPBACK || !onThisTV(u.hostname);
}

module.exports = function createPlex({ readConfig, writeConfig, log, version }) {
  let pending = null; // { id, code, expires_at, finishing: approved, its sign-in under way (it doesn't run out any more) }
  let error = '';
  let pollTimer = null;
  let cache = { at: 0, items: null };

  function account() {
    return readConfig().plex || null; // { token, url, server, serverToken, user }
  }

  // is a, an account read before something was awaited, still the one signed in? (not after a sign-out, or another sign-in)
  function current(a) {
    const now = account();
    return !!now && now.serverToken === a.serverToken && now.url === a.url;
  }

  function headers(token) {
    const cfg = readConfig();
    if (!cfg.plexClient) {
      cfg.plexClient = crypto.randomBytes(12).toString('hex');
      writeConfig(cfg);
    }
    const h = {
      'X-Plex-Product': 'Home+',
      'X-Plex-Version': version,
      'X-Plex-Client-Identifier': cfg.plexClient,
      'X-Plex-Platform': 'webOS',
      'X-Plex-Device': 'LG TV',
      'X-Plex-Device-Name': 'Home+'
    };
    if (token) h['X-Plex-Token'] = token;
    return h;
  }

  function status() {
    const a = account();
    if (pending && !pending.finishing && Date.now() > pending.expires_at) pending = null;
    return {
      connected: !!(a && a.serverToken),
      server: a ? a.server : '',
      user: a ? a.user : '',
      pending: pending ? { code: pending.code, url: 'plex.tv/link', qr: pending.qr } : null,
      error
    };
  }

  // The first server that answers: owned ones first, local addresses before remote, relay last.
  async function pickServer(token) {
    const r = await requestJSON('GET', `${PLEX_CLIENTS}/api/v2/resources?includeHttps=1&includeRelay=1`, { headers: headers(token) });
    if (r.status !== 200 || !Array.isArray(r.json)) throw new Error(`Plex didn't list your servers (${r.status})`);
    const servers = r.json.filter((d) => String(d.provides || '').split(',').includes('server'));
    sortStable(servers, (a, b) => (b.owned ? 1 : 0) - (a.owned ? 1 : 0));
    for (const s of servers) {
      const conns = sortStable((s.connections || []).slice(), (a, b) =>
        (a.relay ? 2 : a.local ? 0 : 1) - (b.relay ? 2 : b.local ? 0 : 1));
      for (const c of conns) {
        if (!c || !validServerUri(c.uri)) continue;
        try {
          const id = await requestJSON('GET', `${c.uri}/identity`, { headers: headers(s.accessToken || token), timeout: 4000 });
          if (id.status === 200) return { url: c.uri.replace(/\/+$/, ''), server: s.name, serverToken: s.accessToken || token };
        } catch (e) { /* try the next address */ }
      }
    }
    return null;
  }

  // Finishes the sign-in a code (p) was approved for: which server, and whose account. If it isn't the code on show any
  // more by the time those have answered (signed out, or another code asked for), nothing is kept.
  async function finish(p, token) {
    const server = await pickServer(token);
    if (pending !== p) return;
    if (!server) {
      error = tr('Signed in, but none of your Plex servers answered from this TV.');
      return;
    }
    let user = '';
    try {
      const u = await requestJSON('GET', `${PLEX_TV}/api/v2/user`, { headers: headers(token) });
      user = (u.json && (u.json.username || u.json.title)) || '';
    } catch (e) { /* the name is only for show */ }
    if (pending !== p) return;
    const cfg = readConfig();
    cfg.plex = Object.assign({ token, user }, server);
    writeConfig(cfg);
    cache = { at: 0, items: null };
    log('plex: connected to', server.server, 'at', server.url);
  }

  async function startLink() {
    error = '';
    const r = await requestJSON('POST', `${PLEX_TV}/api/v2/pins`, { headers: headers() });
    if ((r.status !== 200 && r.status !== 201) || !r.json || !r.json.code) {
      error = tr('Plex didn\'t give a code (%d).', r.status);
      return status();
    }
    const pin = r.json;
    const p = pending = { id: pin.id, code: pin.code, qr: pin.qr || '', expires_at: Date.now() + (pin.expiresIn || 900) * 1000 };
    log('plex: link code issued');
    clearTimeout(pollTimer);
    /* Asks about this code, p, while it's the one on show: after anything awaited, a sign-out or another code asked
     * for meanwhile ends it there, with nothing kept and nothing asked again. */
    const poll = async () => {
      if (pending !== p) return;
      if (Date.now() > p.expires_at) { pending = null; return; }
      try {
        const c = await requestJSON('GET', `${PLEX_TV}/api/v2/pins/${p.id}`, { headers: headers() });
        if (pending !== p) return;
        if (c.status === 200 && c.json && c.json.authToken) {
          /* the code stays the one on show until the sign-in is finished (or has failed): that's how finish() can
           * tell it's still wanted, and a look at status() meanwhile doesn't find neither a code nor an account.
           * Approved, it doesn't run out any more: one that did meanwhile would look like one signed out of */
          p.finishing = true;
          try { await finish(p, c.json.authToken); }
          finally { if (pending === p) pending = null; }
          return;
        }
        if (c.status === 404) {
          error = tr('The code expired. Try again.');
          pending = null;
          return;
        }
      } catch (e) {
        log('plex: poll error', e.message);
      }
      if (pending === p) pollTimer = setTimeout(poll, 3000);
    };
    pollTimer = setTimeout(poll, 3000);
    return status();
  }

  function disconnect() {
    const cfg = readConfig();
    delete cfg.plex;
    writeConfig(cfg);
    clearTimeout(pollTimer);
    pollTimer = null;
    pending = null;
    error = '';
    cache = { at: 0, items: null };
    return status();
  }

  // A Plex metadata item -> the shape of Stremio's Continue Watching items.
  function toItem(a, m) {
    const ep = m.type === 'episode';
    const photo = (p, w, h) => p ? `${a.url}/photo/:/transcode?width=${w}&height=${h}&minSize=1&upscale=1&url=${encodeURIComponent(p)}&X-Plex-Token=${a.serverToken}` : '';
    const art = m.art || m.grandparentArt || '';
    const duration = m.duration || 0, offset = m.viewOffset || 0;
    const clear = (m.Image || []).find((im) => im.type === 'clearLogo'); /* newer servers: the title's logo */
    return {
      id: String(m.ratingKey),
      source: 'plex',
      type: ep ? 'series' : 'movie',
      name: ep ? m.grandparentTitle || m.title : m.title,
      background: photo(art || m.thumb, 1920, 1080),
      // the 16:9 card: an episode's own still; a movie's thumb is a poster, so its art
      thumbnail: photo(ep ? m.thumb || art : art || m.thumb, 480, 270),
      logo: clear && clear.url ? `${a.url}${clear.url}${clear.url.includes('?') ? '&' : '?'}X-Plex-Token=${a.serverToken}` : '', /* PNG, to keep its transparency */
      poster: '',
      season: ep ? m.parentIndex || 0 : 0,
      episode: ep ? m.index || 0 : 0,
      progress: duration ? Math.max(0, Math.min(1, offset / duration)) : 0,
      remainingMin: duration ? Math.max(1, Math.round((duration - offset) / 60000)) : 0,
      lastWatched: m.lastViewedAt ? new Date(m.lastViewedAt * 1000).toISOString() : '',
      deepLink: ''
    };
  }

  async function items() {
    if (cache.items && Date.now() - cache.at < 60 * 1000) return cache.items;
    try {
      return await fetchItems();
    } catch (e) { /* an outage doesn't empty the shelf: the last list stays */
      if (!cache.items) throw e;
      log('plex: refresh failed, keeping the last list:', e.message);
      cache.at = Date.now();
      return cache.items;
    }
  }

  async function fetchItems() {
    const a = account();
    if (!a || !a.serverToken) return [];
    let r = await requestJSON('GET', `${a.url}/hubs/continueWatching?count=16`, { headers: headers(a.serverToken) });
    let list = [];
    if (r.status === 200 && r.json && r.json.MediaContainer) {
      for (const hub of r.json.MediaContainer.Hub || []) list.push(...(hub.Metadata || []));
    } else if (r.status === 404) { /* older servers: On Deck */
      r = await requestJSON('GET', `${a.url}/library/onDeck`, { headers: headers(a.serverToken) });
      if (r.status === 200 && r.json && r.json.MediaContainer) list = r.json.MediaContainer.Metadata || [];
    }
    if (!current(a)) return []; /* signed out (or in as another) while the server answered: what it said isn't kept */
    if (r.status === 401) {
      log('plex: token rejected; sign in again');
      disconnect();
      return [];
    }
    if (r.status !== 200) throw new Error(`Plex Continue Watching failed (${r.status})`);
    cache = { at: Date.now(), items: list.slice(0, 16).map((m) => toItem(a, m)) };
    return cache.items;
  }

  return { status, startLink, disconnect, items };
};
