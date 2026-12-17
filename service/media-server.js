/* What a Jellyfin and an Emby server have in common. Jellyfin began as Emby's code, so both are found on
 * the network, describe a title and list what you're watching in the same way. How you sign in to one is
 * its own (jellyfin.js, emby.js).
 *
 * The row shows what you're partway through, then the next episodes of the shows you're watching.
 */
'use strict';

const crypto = require('crypto');
const dgram = require('dgram');
const { tn } = require('./lang');
const { requestJSON, onThisTV } = require('./net');
const { URL } = require('url');

const TICKS_PER_MIN = 600000000; // their times are 100 ns ticks
const QUERY = 'limit=16&mediaTypes=Video&enableImageTypes=Primary,Backdrop,Thumb,Logo&imageTypeLimit=1&enableUserData=true';

/* id: what it's called in config.json, in the log and on its titles ("jellyfin"); name: its own ("Jellyfin");
 * api: what its routes start with ("", "/emby"); resumeRoutes(userId): where it may list what you're partway
 * through, each ending where the query goes on; forgotten(): Home+ has just been signed out of it. */
module.exports = function createMediaServer({ id, name, api, resumeRoutes, forgotten = () => {}, readConfig, writeConfig, log, version }) {
  let cache = { at: 0, items: null };

  // is a, an account read before something was awaited, still the one signed in? (not after a sign-out, or another sign-in)
  function current(a) {
    const now = account();
    return !!now && now.token === a.token && now.url === a.url;
  }

  function account() {
    return readConfig()[id] || null; // { url, name, userId, user, token }
  }

  function deviceId() {
    const cfg = readConfig(), key = `${id}Device`;
    if (!cfg[key]) {
      cfg[key] = crypto.randomBytes(8).toString('hex');
      writeConfig(cfg);
    }
    return cfg[key];
  }

  // Jellyfin reads Authorization; older servers (and Emby) X-Emby-Authorization.
  function auth(token) {
    let h = `MediaBrowser Client="Home+", Device="LG TV", DeviceId="${deviceId()}", Version="${version}"`;
    if (token) h += `, Token="${token}"`;
    return { Authorization: h, 'X-Emby-Authorization': h };
  }

  function status() {
    const a = account();
    return {
      connected: !!(a && a.token),
      server: a ? a.name : '',
      user: a ? a.user : '',
      serverUrl: readConfig()[`${id}Server`] || ''
    };
  }

  // an answer's address: a web server on the network, not this TV (any device on the network can answer)
  function onNetwork(address) {
    let u;
    try { u = new URL(String(address)); } catch (e) { return false; }
    return (u.protocol === 'http:' || u.protocol === 'https:') && !onThisTV(u.hostname);
  }

  // Servers on this network answer "who is JellyfinServer?" (or EmbyServer) on UDP 7359.
  function discover(ms = 2500) {
    return new Promise((resolve) => {
      const found = new Map();
      const sock = dgram.createSocket('udp4');
      let finished = false;
      const done = () => {
        if (finished) return;
        finished = true;
        try { sock.close(); } catch (e) { /* closed */ }
        resolve([...found.values()]);
      };
      sock.on('message', (msg) => {
        try {
          const s = JSON.parse(String(msg));
          if (s.Address && onNetwork(s.Address)) found.set(s.Id || s.Address, { url: String(s.Address).replace(/\/+$/, ''), name: s.Name || name });
        } catch (e) { /* not one's answer */ }
      });
      sock.on('error', (e) => { log(`${id}: discovery failed`, e.message); done(); });
      sock.bind(() => {
        try {
          sock.setBroadcast(true);
          sock.send(Buffer.from(`who is ${name}Server?`), 7359, '255.255.255.255');
        } catch (e) { log(`${id}: discovery failed`, e.message); }
        setTimeout(done, ms);
      });
    });
  }

  // A server's address as someone typed it, without what isn't part of it; an error says why it can't be one.
  function address(typed) {
    const u = String(typed || '').trim().replace(/^https?:\/\//i, (s) => s.toLowerCase());
    if (u && !/^https?:\/\//.test(u)) throw new Error(tn('The server URL must start with http:// or https://'));
    let parsed;
    try { parsed = new URL(u); } catch (e) { parsed = null; }
    if (!parsed || !parsed.hostname) throw new Error(tn('That doesn’t look like a valid server URL'));
    return u.replace(/\/+$/, '');
  }

  // A server's address to use without looking for one on the network; "" forgets it.
  function setServer(url) {
    const cfg = readConfig();
    if (String(url || '').trim()) cfg[`${id}Server`] = address(url);
    else delete cfg[`${id}Server`];
    writeConfig(cfg);
  }

  // Signed in: { url, name, userId, user, token }
  function remember(a) {
    const cfg = readConfig();
    cfg[id] = a;
    writeConfig(cfg);
    cache = { at: 0, items: null };
    log(`${id}: connected to`, a.name, 'as', a.user);
  }

  function forget() {
    const cfg = readConfig();
    delete cfg[id];
    writeConfig(cfg);
    cache = { at: 0, items: null };
    forgotten();
  }

  // Signing out ends Home+'s session on the server too, so the TV leaves its Devices list.
  async function signOut() {
    const a = account();
    if (a && a.token) {
      try { await requestJSON('POST', `${a.url}${api}/Sessions/Logout`, { headers: auth(a.token), timeout: 4000 }); } catch (e) { /* best effort */ }
    }
    forget();
  }

  // A title of the server's -> the shape of Stremio's Continue Watching items.
  function toItem(a, it) {
    const ep = it.Type === 'Episode';
    const ud = it.UserData || {};
    const run = it.RunTimeTicks || 0, pos = ud.PlaybackPositionTicks || 0;
    const img = (of, type, w, tag) => `${a.url}${api}/Items/${of}/Images/${type}?maxWidth=${w}&quality=85${tag ? `&tag=${tag}` : ''}&api_key=${a.token}`;
    const tags = it.ImageTags || {};
    let background = '';
    if (it.BackdropImageTags && it.BackdropImageTags.length) background = img(it.Id, 'Backdrop', 1920, it.BackdropImageTags[0]);
    else if (it.ParentBackdropItemId) background = img(it.ParentBackdropItemId, 'Backdrop', 1920, (it.ParentBackdropImageTags || [])[0]);
    else if (ep && tags.Primary) background = img(it.Id, 'Primary', 1920, tags.Primary);
    else if (tags.Thumb) background = img(it.Id, 'Thumb', 1920, tags.Thumb);
    else if (it.ParentThumbItemId) background = img(it.ParentThumbItemId, 'Thumb', 1920, it.ParentThumbImageTag);
    // the 16:9 card: an episode's own still, else a landscape thumb, else the backdrop
    let thumbnail = '';
    if (ep && tags.Primary) thumbnail = img(it.Id, 'Primary', 480, tags.Primary);
    else if (tags.Thumb) thumbnail = img(it.Id, 'Thumb', 480, tags.Thumb);
    else if (it.ParentThumbItemId) thumbnail = img(it.ParentThumbItemId, 'Thumb', 480, it.ParentThumbImageTag);
    else if (background) thumbnail = background.replace('maxWidth=1920', 'maxWidth=480');
    // the title's logo: the series' for an episode
    let logo = '';
    if (tags.Logo) logo = img(it.Id, 'Logo', 500, tags.Logo);
    else if (it.ParentLogoItemId) logo = img(it.ParentLogoItemId, 'Logo', 500, it.ParentLogoImageTag);
    return {
      id: it.Id,
      source: id,
      type: ep ? 'series' : 'movie',
      name: ep ? it.SeriesName || it.Name : it.Name,
      background,
      thumbnail,
      logo,
      poster: '',
      season: ep ? it.ParentIndexNumber || 0 : 0,
      episode: ep ? it.IndexNumber || 0 : 0,
      positionTicks: pos,
      progress: run ? Math.max(0, Math.min(1, pos / run)) : (ud.PlayedPercentage || 0) / 100,
      remainingMin: run ? Math.max(1, Math.round((run - pos) / TICKS_PER_MIN)) : 0,
      lastWatched: ud.LastPlayedDate || '',
      deepLink: ''
    };
  }

  async function call(method, a, path, timeout) {
    const r = await requestJSON(method, a.url + api + path, { headers: auth(a.token), timeout });
    if (r.status === 401) {
      if (current(a)) { /* (not the token of a sign-in that's over: the one there is now stays) */
        log(`${id}: token rejected; sign in again`);
        forget();
      }
      return null;
    }
    return r;
  }

  const get = (a, path) => call('GET', a, path);

  // fresh: it's read again, however new the list is
  async function items(fresh) {
    if (!fresh && cache.items && Date.now() - cache.at < 60 * 1000) return cache.items;
    try {
      return await fetchItems();
    } catch (e) { /* an outage doesn't empty the shelf: the last list stays */
      if (!cache.items) throw e;
      log(`${id}: refresh failed, keeping the last list:`, e.message);
      cache.at = Date.now();
      return cache.items;
    }
  }

  async function fetchItems() {
    const a = account();
    if (!a || !a.token) return [];
    let resume = null;
    for (const route of resumeRoutes(a.userId)) {
      resume = await get(a, route + QUERY);
      if (!resume) return []; /* (signed out) */
      if (resume.status !== 404) break;
    }
    if (resume.status !== 200 || !resume.json) throw new Error(`${name} resume failed (${resume.status})`);
    const next = await get(a, `/Shows/NextUp?userId=${a.userId}&limit=10&enableImageTypes=Primary,Backdrop,Thumb,Logo&imageTypeLimit=1&enableUserData=true`);
    if (!next) return []; /* (signed out) */
    const list = (resume.json.Items || []).map((it) => toItem(a, it));
    const seen = new Set(list.map((it) => it.id));
    for (const it of (next.status === 200 && next.json && next.json.Items) || []) {
      if (!seen.has(it.Id)) list.push(toItem(a, it));
    }
    if (!current(a)) return []; /* signed out (or in as another) while the server answered: that list isn't kept */
    cache = { at: Date.now(), items: list.slice(0, 16) };
    return cache.items;
  }

  // A title as the list has it now. OK doesn't wait on the server before its app opens: it may be asleep, and
  // playing the title reads the list again anyway. Only with no list yet (the service has just started) is it asked.
  async function known(title) {
    return (cache.items || await items()).find((it) => it.id === title);
  }

  return { account, deviceId, auth, status, discover, address, setServer, remember, signOut, call, get, items, known };
};
