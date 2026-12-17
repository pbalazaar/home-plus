/* Jellyfin: Continue Watching from your own server (its list, its titles and its address: media-server.js).
 *
 * Sign-in is Quick Connect: Home+ finds the server on the local network (it
 * answers a UDP broadcast on port 7359), asks it for a code, and you approve
 * that code in any Jellyfin app you're signed in to (Settings -> Quick
 * Connect). No password touches the TV. A server that isn't on this network
 * can be given by URL instead (setServer, or POST /api/jellyfin/server).
 *
 * OK on a title plays it in Jellyfin's own app (playOnTV). That app reads no
 * launch parameters, but it obeys its server, and the server can be asked.
 */
'use strict';

const { tr } = require('./lang');
const { requestJSON } = require('./net');
const createMediaServer = require('./media-server');

const TV_DEVICE = 'LG Smart TV'; // what Jellyfin's web client calls a webOS TV
// On the C3, with the server on the same network, the app's session came 4.5 s after a cold start and
// playback about 2.5 s after PlayNow: these leave room for a slower server
const SESSION_WAIT_MS = 25000, START_WAIT_MS = 15000, POLL_MS = 1000;
const REGISTER_MS = 4000; // how long a server that takes the call but doesn't answer (it's asleep) is given
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

module.exports = function createJellyfin({ readConfig, writeConfig, log, version }) {
  let pending = null; // { code, secret, url, name, expires_at, finishing: approved, its sign-in under way (it doesn't run out meanwhile) }
  let error = '';
  let notFound = false;
  let pollTimer = null;

  const server = createMediaServer({
    id: 'jellyfin', name: 'Jellyfin', api: '',
    // 10.9 and later; older servers have the per-user route
    resumeRoutes: (userId) => [`/UserItems/Resume?userId=${userId}&`, `/Users/${userId}/Items/Resume?`],
    forgotten: () => {
      clearTimeout(pollTimer);
      pollTimer = null;
      pending = null;
      error = '';
      notFound = false;
    },
    readConfig, writeConfig, log, version
  });
  const { account, auth, call, deviceId, get, items, known } = server;

  function status() {
    if (pending && !pending.finishing && Date.now() > pending.expires_at) pending = null;
    return Object.assign(server.status(), {
      pending: pending ? { code: pending.code, server: pending.name } : null,
      notFound,
      error
    });
  }

  // Signs in with a code (p) that was approved. If it isn't the code on show any more by the time the server has
  // answered (signed out, or another code asked for), nothing is kept.
  async function finish(p) {
    const r = await requestJSON('POST', `${p.url}/Users/AuthenticateWithQuickConnect`, { headers: auth(), body: { Secret: p.secret } });
    if (pending !== p) return;
    if (r.status !== 200 || !r.json || !r.json.AccessToken) throw new Error(`sign-in failed (${r.status})`);
    server.remember({ url: p.url, name: p.name, userId: r.json.User && r.json.User.Id, user: r.json.User && r.json.User.Name, token: r.json.AccessToken });
  }

  // Finds the server, asks it for a Quick Connect code, then waits for approval.
  async function startLink() {
    error = '';
    notFound = false;
    const given = server.status().serverUrl;
    let at = given ? { url: given, name: 'Jellyfin' } : null;
    if (!at) {
      const found = await server.discover();
      log('jellyfin: found', found.length, 'server(s)');
      at = found[0] || null;
    }
    if (!at) {
      notFound = true;
      error = tr('No Jellyfin server found on this network.');
      return status();
    }
    const r = await requestJSON('POST', `${at.url}/QuickConnect/Initiate`, { headers: auth() });
    if (r.status === 401 || r.status === 403) {
      error = tr('Quick Connect is off on this server. Turn it on in Jellyfin: Dashboard → General.');
      return status();
    }
    if (r.status !== 200 || !r.json || !r.json.Secret) {
      error = tr('%s didn\'t start Quick Connect (%d).', at.name, r.status);
      return status();
    }
    const p = pending = { code: r.json.Code, secret: r.json.Secret, url: at.url, name: at.name, expires_at: Date.now() + 10 * 60 * 1000 };
    log('jellyfin: Quick Connect code issued by', at.name);
    clearTimeout(pollTimer);
    /* Asks about this code, p, while it's the one on show: after anything awaited, a sign-out or another code asked
     * for meanwhile ends it there, with nothing kept and nothing asked again. */
    const poll = async () => {
      if (pending !== p) return;
      if (Date.now() > p.expires_at) { pending = null; return; }
      try {
        const c = await requestJSON('GET', `${p.url}/QuickConnect/Connect?secret=${encodeURIComponent(p.secret)}`, { headers: auth() });
        if (pending !== p) return;
        if (c.status === 200 && c.json && c.json.Authenticated) {
          p.finishing = true; /* (approved: one that ran out while the server signs it in would look like one signed out of) */
          try { await finish(p); }
          finally { p.finishing = false; }
          if (pending === p) pending = null;
          return;
        }
        if (c.status === 404) { /* the server forgot the request: start over */
          error = tr('The code expired. Try again.');
          pending = null;
          return;
        }
      } catch (e) {
        log('jellyfin: poll error', e.message);
      }
      if (pending === p) pollTimer = setTimeout(poll, 3000);
    };
    pollTimer = setTimeout(poll, 3000);
    return status();
  }

  // A server Home+ can't find on its own (another network, or a reverse proxy).
  function setServer(url) {
    server.setServer(url);
    error = '';
    notFound = false;
    return status();
  }

  async function disconnect() {
    await server.signOut();
    return status();
  }

  async function sessions(a) {
    const r = await get(a, '/Sessions');
    if (!r) throw new Error('signed out');
    if (r.status !== 200 || !Array.isArray(r.json)) throw new Error(`sessions failed (${r.status})`);
    return r.json;
  }

  // Normalize IPv4-mapped IPv6 addresses (::ffff:192.168.1.50 -> 192.168.1.50) so dual-stack
  // connections between Home+ (Node) and the TV's Jellyfin app match the same host.
  const endpoint = (ep) => String(ep || '').trim().toLowerCase().replace(/^::ffff:/, '');

  function isTvSession(s) {
    if (!s || s.DeviceId === deviceId()) return false;
    const dev = String(s.DeviceName || ''), client = String(s.Client || '');
    return dev === TV_DEVICE || dev.indexOf(TV_DEVICE) === 0 || /\bwebos\b/i.test(dev) || /webos/i.test(client);
  }

  // This TV's sessions in the server's list: LG/webOS TV sessions reaching the server from the address
  // Home+ does. Home+'s own entry shows that address, which Docker or a proxy can make something other
  // than the TV's. The address is empty on an entry that hasn't registered, and two empty ones aren't
  // one address.
  function tvSessions(list) {
    const me = list.find((s) => s.DeviceId === deviceId());
    const mine = me ? endpoint(me.RemoteEndPoint) : '';
    if (!mine) return [];
    return list.filter((s) => isTvSession(s) && endpoint(s.RemoteEndPoint) === mine);
  }

  // Compact, non-sensitive summary for the log when no matching TV session appeared.
  function describeSessions(list) {
    const me = list.find((s) => s.DeviceId === deviceId());
    const mine = me ? endpoint(me.RemoteEndPoint) : '';
    const others = list.filter((s) => s && s.DeviceId !== deviceId()).slice(0, 6).map((s) =>
      `${s.Client || '?'}/${s.DeviceName || '?'}(remote=${!!s.SupportsRemoteControl},same=${!!(mine && endpoint(s.RemoteEndPoint) === mine)})`);
    return `me=${me ? (mine ? 'ok' : 'no-ip') : 'missing'} others=[${others.join(', ')}]`;
  }

  // OK on a title (item: { id, fromStart }): tells Jellyfin's app on this TV to play it, from where it stopped.
  // The app has just been opened: a hidden one doesn't play, it holds the command till it's opened. Answers
  // whether the title started; stillWanted() going false ends it at once, and it stays quiet about that.
  async function playOnTV(item, stillWanted, { sessionMs = SESSION_WAIT_MS, startMs = START_WAIT_MS, pollMs = POLL_MS, registerMs = REGISTER_MS } = {}) {
    const began = Date.now();
    const say = (...what) => log(`jellyfin: resume ${item.id} (${((Date.now() - began) / 1000).toFixed(1)} s):`, ...what);
    try {
      const a = account();
      if (!a) {
        say('signed out');
        return false;
      }
      // First, so a server that isn't there is found out at once. It notes where it sees Home+ from when Home+
      // registers, whatever entry it may have had
      const registered = await call('POST', a, '/Sessions/Capabilities', registerMs);
      if (!registered || registered.status >= 300) throw new Error(`registering failed (${registered ? registered.status : 'signed out'})`);
      const title = (await items(true)).find((it) => it.id === item.id); /* its position, as of now */
      if (!title) {
        say('it has left the list');
        return false;
      }
      const end = Date.now() + sessionMs;
      let session, doubled = false, lastList = [];
      for (;;) {
        if (!stillWanted()) return false;
        lastList = await sessions(a);
        const open = tvSessions(lastList).filter((s) => s.SupportsRemoteControl);
        if (open.length === 1) {
          session = open[0];
          break;
        }
        if (open.length > 1 && !doubled) { /* it never guesses */
          doubled = true;
          say('two sessions at this address: picking neither');
        }
        if (Date.now() >= end) {
          say('no session for this TV;', describeSessions(lastList));
          return false;
        }
        await sleep(pollMs);
      }
      if (!stillWanted()) return false; /* (it may have left while the list was on its way) */
      const ticks = item.fromStart ? 0 : title.positionTicks;
      say('PlayNow from', ticks, 'to', session.Client, session.Id);
      const sent = await call('POST', a, `/Sessions/${encodeURIComponent(session.Id)}/Playing?playCommand=PlayNow&itemIds=${encodeURIComponent(item.id)}&startPositionTicks=${ticks}`);
      if (!sent || sent.status >= 300) throw new Error(`PlayNow failed (${sent ? sent.status : 'signed out'})`);
      // not only the session it went to: playback is often reported on another of this TV's
      for (const until = Date.now() + startMs; Date.now() < until;) {
        await sleep(pollMs);
        if (!stillWanted()) return false;
        const playing = tvSessions(await sessions(a)).find((s) => s.NowPlayingItem && s.NowPlayingItem.Id === item.id);
        if (playing) {
          say('playing on', playing.Client, playing.Id);
          return true;
        }
      }
      say('it didn\'t start');
      return false;
    } catch (e) { /* the server can't be reached, or won't: the app stays open */
      say('failed:', e.message);
      return false;
    }
  }

  return { status, startLink, setServer, disconnect, items, known, playOnTV };
};
