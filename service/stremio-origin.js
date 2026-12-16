/* Stremio Origin (tv.stremioorigin.app, github.com/stremio-origin/webos), a native Stremio for webOS.
 *
 * OK on a Stremio card: since 1.2 the app opens a title named at its launch, {"contentTarget": "stremio:///detail/
 * <type>/<id>[/<videoId>]"} (upstream's #129), as its own Continue Watching card does: the stream it kept for the
 * title, from its place (else its best stream when that's on, else the title's page); a title not in its Continue
 * Watching, on its page. It acts on it once its Home is up, after Who's watching (shown at start with two profiles or
 * more). It reads the link only as it starts (its first argument): webOS brings a running app back without it. So one
 * already running is closed first, and launched with the link once it has stopped (link, closed). An app older than
 * 1.2 reads no link (takesLinks): paired, its receiver plays the title from its place instead, as below.
 *
 * Play From Beginning: the link can't say "from the start", but its phone remote can, through a receiver of its own
 * on this TV: a WebSocket on port 8765 while the app runs (it takes the LAN and 127.x, four at once; it pings after
 * 20 s of quiet and lets go after 60). A remote pairs once: {"t":"pair"} has the app show a 4-digit code on its own
 * screen, and that code, sent back on the same connection within two minutes, gets a token ({"t":"paired"}; three
 * wrong codes lock pairing for a minute). Home+ pairs the same way, the code typed in Home+ (config.json:
 * stremioOriginToken). Then Play From Beginning opens the app ({"cast":1}: no trailer before the title) and sends
 * {"t":"hello"} with the token and {"t":"playbest"}: the title, its episode and where to start. The app picks the
 * stream by its own best-stream rules there. The connection stays open while the app runs, so its "Phone connected"
 * shows once a run, and "Phone disconnected" never over what plays. */
'use strict';

const net = require('net');
const crypto = require('crypto');
const fs = require('fs');
const path = require('path');

const APP = 'tv.stremioorigin.app';
const APPMGR = 'luna://com.webos.applicationManager';
const RECEIVER = (process.env.HOMEPLUS_STREMIO_ORIGIN || '127.0.0.1:8765').split(':');
const HOST = RECEIVER[0], PORT = Number(RECEIVER[1]) || 8765;
const GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11'; /* RFC 6455's, for Sec-WebSocket-Accept */
const REACH_MS = Number(process.env.HOMEPLUS_STREMIO_ORIGIN_REACH_MS) || 20000; /* the app's start, from closed */
const CLOSE_MS = Number(process.env.HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS) || 8000; /* how long it may take to quit */
const CODE_MS = 120000; /* how long the app's code is good for */
const LINK_MAX = 400; /* the app keeps a link shorter than this (its launchLink) */
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/* The link that opens item in Stremio Origin, or null for one it can't carry. The ids go as Stremio has them: the app
 * reads no %-escapes, compares them as text with its Continue Watching's, and splits the link at "/". A film is its
 * own video, and goes without it: its card there may keep none, and then a video wouldn't match. */
function titleLink(item) {
  const vid = item.videoId && item.videoId !== item.id ? item.videoId : '';
  const parts = [item.type || 'movie', item.id || ''].concat(vid ? [vid] : []);
  const l = 'stremio:///detail/' + parts.join('/');
  return parts.every((p) => typeof p === 'string' && p && p.indexOf('/') < 0) && l.length < LINK_MAX ? l : null;
}

/* the version in an app's own appinfo.json, in its folder; '' when that can't be read */
function versionOnDisk(folder) {
  if (typeof folder !== 'string' || !folder) return '';
  try {
    const v = JSON.parse(fs.readFileSync(path.join(folder, 'appinfo.json'), 'utf8')).version;
    return typeof v === 'string' ? v : '';
  } catch (e) {
    return '';
  }
}

/* A client's frame: masked, as a client's must be (RFC 6455 5.1); never longer than 64 KB (the receiver's limit) */
function frame(op, payload) {
  const data = Buffer.from(payload || '');
  const head = data.length < 126 ? Buffer.from([0x80 | op, 0x80 | data.length])
    : Buffer.from([0x80 | op, 0x80 | 126, data.length >> 8, data.length & 255]);
  const mask = crypto.randomBytes(4), out = Buffer.alloc(data.length);
  for (let i = 0; i < data.length; i++) out[i] = data[i] ^ mask[i & 3];
  return Buffer.concat([head, mask, out]);
}

/* The receiver's frames (never masked, never in pieces): its messages to whoever waits for one, its pings answered.
 * What's left over (a frame still arriving) is returned. */
function frames(c, buf) {
  while (buf.length >= 2) {
    let n = buf[1] & 127, at = 2;
    if (n === 126) {
      if (buf.length < 4) break;
      n = buf.readUInt16BE(2);
      at = 4;
    } else if (n === 127) { /* (it sends nothing that long) */
      c.sock.destroy();
      return Buffer.alloc(0);
    }
    if (buf.length < at + n) break;
    const op = buf[0] & 15, data = buf.slice(at, at + n);
    buf = buf.slice(at + n);
    if (op === 9) c.sock.write(frame(10, data));
    else if (op === 8) c.sock.end(frame(8, data.slice(0, 2)));
    else if (op === 1 && c.waits.length) { /* (about once a second while a title plays: read only when asked for) */
      let m = null;
      try { m = JSON.parse(data.toString('utf8')); } catch (e) { /* not JSON: nothing for us */ }
      if (m) c.waits.slice().forEach((w) => w(m));
    }
  }
  return buf;
}

/* A connection to the receiver, upgraded to a WebSocket; null if nothing answers (the app isn't running, or is still
 * starting) */
function open() {
  return new Promise((resolve) => {
    const key = crypto.randomBytes(16).toString('base64');
    const accept = crypto.createHash('sha1').update(key + GUID).digest('base64');
    const sock = net.connect(PORT, HOST);
    const c = { sock, open: true, authed: false, waits: [] };
    c.send = (o) => { if (c.open) sock.write(frame(1, JSON.stringify(o))); };
    let buf = Buffer.alloc(0), up = false, settled = false;
    const done = (v) => { if (!settled) { settled = true; resolve(v); } };
    sock.setNoDelay(true);
    sock.setTimeout(3000, () => sock.destroy()); /* (the upgrade's: none once it's a WebSocket) */
    sock.on('connect', () => sock.write(`GET / HTTP/1.1\r\nHost: ${HOST}:${PORT}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n` +
      `Sec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`));
    sock.on('data', (d) => {
      buf = Buffer.concat([buf, d]);
      if (!up) {
        const end = buf.indexOf('\r\n\r\n');
        if (end < 0) {
          if (buf.length > 65536) sock.destroy();
          return;
        }
        const head = buf.slice(0, end).toString('latin1');
        buf = buf.slice(end + 4);
        if (!/^HTTP\/1\.1 101 /.test(head) || head.indexOf(accept) < 0) {
          sock.destroy();
          return;
        }
        up = true;
        sock.setTimeout(0);
        done(c);
      }
      buf = frames(c, buf);
    });
    sock.on('error', () => {}); /* (close follows) */
    sock.on('close', () => {
      c.open = false;
      const waits = c.waits;
      c.waits = [];
      waits.forEach((w) => w(null));
      done(null);
    });
  });
}

/* The first message on c that test() takes, or null: none within ms, or the connection gone */
function wait(c, test, ms) {
  return new Promise((resolve) => {
    if (!c.open) return resolve(null);
    const w = (m) => {
      if (m && !test(m)) return;
      clearTimeout(timer);
      const i = c.waits.indexOf(w);
      if (i >= 0) c.waits.splice(i, 1);
      resolve(m);
    };
    const timer = setTimeout(() => w(null), ms);
    c.waits.push(w);
  });
}

module.exports = function createStremioOrigin({ log, readConfig, writeConfig, luna }) {
  let link = null; /* the connection, while the app runs */
  let pairing = null; /* { c, at }: the app shows a code, asked for on c */
  let asking = false; /* pair() is still trying to reach the app */
  let asked = 0; /* pair()'s runs: cancel() ends the one under way */

  /* the connection, opened if it isn't: the app may be starting (from closed, a few seconds), so it's tried every half
   * second for REACH_MS while wanted() */
  async function reach(wanted) {
    const until = Date.now() + REACH_MS;
    while (!link || !link.open) {
      const c = await open();
      if (c) {
        link = c;
        c.sock.on('close', () => {
          if (link === c) link = null;
          if (pairing && pairing.c === c) pairing = null;
        });
      } else if (Date.now() > until || !wanted()) {
        return null;
      } else {
        await sleep(500);
      }
    }
    return link;
  }

  /* Home+ forgets its token (the app keeps it, among its last eight: it has no way to be told) */
  function forget(why) {
    const cfg = readConfig();
    if (cfg.stremioOriginToken) {
      delete cfg.stremioOriginToken;
      writeConfig(cfg);
      log('stremio origin: unpaired', why || '');
    }
    pairing = null;
    if (link) link.sock.destroy();
  }

  /* hello, with Home+'s token: true, 'denied' (the app no longer knows it: forgotten here too), or false (gone) */
  async function hello(c) {
    if (c.authed) return true;
    const token = readConfig().stremioOriginToken;
    if (!token) return 'denied';
    c.send({ t: 'hello', token });
    const m = await wait(c, (x) => x.t === 'ready' || x.t === 'denied', 5000);
    if (m && m.t === 'ready') {
      c.authed = true;
      return true;
    }
    if (m && m.t === 'denied') {
      forget('(Stremio Origin no longer knew it)');
      return 'denied';
    }
    return false;
  }

  function status() {
    const p = pairing;
    return { paired: !!readConfig().stremioOriginToken, pairing: !!p && p.c.open && Date.now() - p.at < CODE_MS, asking };
  }

  /* Asks the app for a code, which it shows on its own screen (the app is opening: the caller's launch).
   * {} once it does, or { error: 'unreachable' | 'locked' | 'cancelled' (cancel() came first) } */
  async function pair() {
    const run = ++asked;
    let c = null;
    asking = true;
    try {
      c = await reach(() => run === asked);
    } finally {
      if (run === asked) asking = false;
    }
    if (run !== asked) return { error: 'cancelled' };
    if (!c) return { error: 'unreachable' };
    c.send({ t: 'pair' });
    const p = pairing = { c, at: Date.now() }; /* (up from now: cancel() takes it away) */
    const m = await wait(c, (x) => x.t === 'error', 800); /* (only a refusal answers) */
    if (pairing !== p) return { error: 'cancelled' }; /* (or paired already: it's done) */
    if (m) {
      pairing = null;
      return { error: m.msg === 'locked' ? 'locked' : 'unreachable' };
    }
    log('stremio origin: its code is on its screen');
    return {};
  }

  /* the code, as typed in Home+: { paired: true }, or { error: 'wrong' (it's still asking), 'locked' (for a minute),
   * 'expired' (no code is up: the app closed, or two minutes went by) } */
  async function code(digits) {
    const p = pairing;
    if (!p || !p.c.open || Date.now() - p.at > CODE_MS) {
      pairing = null;
      return { error: 'expired' };
    }
    p.c.send({ t: 'pair', code: String(digits) });
    const m = await wait(p.c, (x) => x.t === 'paired' || x.t === 'error', 5000);
    if (m && m.t === 'paired' && /^[0-9a-f]{32}$/.test(m.token || '')) {
      pairing = null;
      const cfg = readConfig();
      cfg.stremioOriginToken = m.token;
      writeConfig(cfg);
      log('stremio origin: paired');
      await hello(p.c); /* (this connection from now on: "Phone connected" once) */
      return { paired: true };
    }
    if (m && m.msg === 'wrong code') return { error: 'wrong' };
    pairing = null;
    return { error: m && m.msg === 'locked' ? 'locked' : 'expired' };
  }

  /* the pairing given up: its connection closed, so the app takes its code off its screen (one still reaching the app
   * asks for none) */
  function cancel() {
    const p = pairing;
    asked++;
    asking = false;
    pairing = null;
    if (p && !p.c.authed) p.c.sock.destroy();
  }

  /* Has the app play a Continue Watching title, from where it was left, or (fromStart) from its start; the app is
   * opening (the caller's launch). { played: true } once it's choosing the title's stream, { unpaired: true } when it
   * doesn't know Home+, else { played: false } (it didn't answer, or wanted() said to stop) */
  async function play(item, fromStart, wanted = () => true) {
    if (!readConfig().stremioOriginToken) return { played: false, unpaired: true };
    const c = await reach(wanted);
    if (!c || !wanted()) return { played: false };
    const said = await hello(c);
    if (said === 'denied') return { played: false, unpaired: true };
    if (!said || !wanted()) return { played: false };
    c.send({
      t: 'playbest', title: item.name || '', pos: fromStart ? 0 : Math.max(0, Math.floor(item.position || 0)),
      meta: { type: item.type || 'movie', id: item.id, vid: item.videoId || item.id, poster: item.poster || '', background: item.background || '',
        logo: item.logo || '', season: item.season || 0, episode: item.episode || 0 }
    });
    const m = await wait(c, (x) => x.t === 'error' || (x.t === 'state' && x.s !== 'idle' && x.id === item.id), 10000);
    log('stremio origin: play', item.videoId || item.id, m ? (m.t === 'state' ? m.s : `refused (${m.msg})`) : 'no answer');
    return { played: !!m && m.t === 'state' };
  }

  /* Whether the app installed opens a title named at its launch: 1.2 and later (a version nobody says: yes). Its own
   * appinfo.json says which it is: getAppInfo's version is the one webOS read at its install, so an app updated in
   * place since (its files copied over) still shows the old one there. */
  async function takesLinks() {
    const r = await luna(APPMGR + '/getAppInfo', { id: APP });
    const info = (r && r.appInfo) || {};
    const v = /^(\d+)\.(\d+)/.exec(versionOnDisk(info.folderPath) || info.version || '');
    return !v || Number(v[1]) > 1 || (Number(v[1]) === 1 && Number(v[2]) >= 2);
  }

  /* whether webOS runs the app (a failed answer: as if not) */
  async function running() {
    const r = await luna(APPMGR + '/running', {});
    return !!r && r.returnValue !== false && (r.running || []).some((x) => x.id === APP);
  }

  /* Before a launch with a link: the app closed if it runs, and waited for till it has stopped (CLOSE_MS at most: then
   * it's launched all the same). false when wanted() says no meanwhile: nothing is to be launched. */
  async function closed(wanted = () => true) {
    if (!(await running())) return wanted();
    log('stremio origin: closing it, to open it with the title (it reads one only as it starts)');
    await luna(APPMGR + '/closeByAppId', { id: APP });
    const until = Date.now() + CLOSE_MS;
    while (wanted() && await running()) {
      if (Date.now() > until) {
        log('stremio origin: still running', CLOSE_MS, 'ms after it was closed');
        break;
      }
      await sleep(150);
    }
    return wanted();
  }

  return { APP, status, pair, code, cancel, forget, play, link: titleLink, takesLinks, closed };
};
