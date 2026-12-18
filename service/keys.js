// The keys page: TMDB's key, Trakt's Client ID (and an older app's optional Secret), a Google client's ID and secret for
// YouTube (youtube.js), and a manual Jellyfin server URL (jellyfin.js), entered on a phone rather than typed with the remote. The TV shows a QR code (qr.js) for a link to this page, served on the local network
// while it's asked for: on a port of its own, at a path no one can guess (128 random bits), and only
// until the keys are saved or KEYS_TTL_MS goes by. The service's own API stays on 127.0.0.1.
// Opened for Emby, it's a sign-in instead: Emby takes a user name and a password (emby.js). Opened for a wallpaper, it
// takes a picture (wallpaper.js): the page's script cuts it to the screen's shape and size, and sends that.
'use strict';

const http = require('http');
const os = require('os');
const crypto = require('crypto');
const qr = require('./qr');
const { sortStable } = require('./sort');
const { tr, tn, shown } = require('./lang');
const { URLSearchParams } = require('url');
const { cut, MAX_BYTES: PICTURE_MAX } = require('./wallpaper');

const TTL_MS = Number(process.env.HOMEPLUS_KEYS_TTL_MS) || 10 * 60 * 1000;

// the TV's address on the local network: Wi-Fi or Ethernet, IPv4
function lanAddress() {
  const all = os.networkInterfaces();
  const names = sortStable(Object.keys(all), (a, b) => (/^(wlan|eth|en)/.test(b) ? 1 : 0) - (/^(wlan|eth|en)/.test(a) ? 1 : 0));
  for (const name of names) {
    for (const a of all[name] || []) {
      if ((a.family === 'IPv4' || a.family === 4) && !a.internal) return a.address;
    }
  }
  return '';
}

const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

// A sentence with the page's own links where its placeholders are. The sentence is escaped as any text is, and
// only then are the links put in: a translation brings no markup of its own.
function links(text, ...parts) {
  let next = 0;
  return esc(text).replace(/%%|%(?:(\d+)\$)?s/g, (m, num) => (m === '%%' ? '%' : parts[num ? num - 1 : next++]));
}

function keysForm({ tmdbSet, traktSet, youtubeSet, jellyfinSet, jellyfinUrl = '' }) {
  const set = (on) => esc(on ? tr('set up') : tr('not set up'));
  return `
<form method="post">
  <h2>TMDB <span>${set(tmdbSet)}</span></h2>
  <p>${esc(tr('What\'s popular on streaming apps.'))}
  ${links(tr('Make a free account at themoviedb.org, then under %s copy the API key (or the API Read Access Token).'),
    `<a href="https://www.themoviedb.org/settings/api">${esc(tr('Settings → API'))}</a>`)}</p>
  <label>${esc(tr('API key or Read Access Token'))}<input name="tmdbKey" autocomplete="off" autocapitalize="off" spellcheck="false"></label>
  <h2>Trakt <span>${set(traktSet)}</span></h2>
  <p>${esc(tr('Your Trakt progress in Continue Watching.'))}
  ${links(tr('Create an app at %s with %s as its reply URI, then copy its Client ID.'),
    '<a href="https://developer.trakt.tv/apps">developer.trakt.tv/apps</a>', '<code>http://localhost</code>')}</p>
  <label>${esc(tr('Client ID'))}<input name="traktClientId" autocomplete="off" autocapitalize="off" spellcheck="false"></label>
  <label>${esc(tr('Client Secret (optional, for older apps)'))}<input name="traktClientSecret" autocomplete="off" autocapitalize="off" spellcheck="false"></label>
  <h2>YouTube <span>${set(youtubeSet)}</span></h2>
  <p>${esc(tr('New videos from your subscriptions in YouTube\'s Top Shelf.'))}
  ${links(tr('In the %s, make a project, turn on the YouTube Data API v3, and create an OAuth client of the type “TVs and Limited Input devices”.'),
    `<a href="https://console.cloud.google.com/">${esc(tr('Google Cloud console'))}</a>`)}
  ${esc(tr('Copy its Client ID and secret.'))}
  ${esc(tr('The README\'s YouTube section has every step.'))}</p>
  <label>${esc(tr('Client ID'))}<input name="youtubeClientId" autocomplete="off" autocapitalize="off" spellcheck="false"></label>
  <label>${esc(tr('Client secret'))}<input name="youtubeClientSecret" autocomplete="off" autocapitalize="off" spellcheck="false"></label>
  <h2>Jellyfin <span>${set(jellyfinSet)}</span></h2>
  <p>${esc(tr('Your Jellyfin server\'s address, if Home+ couldn\'t find it on its own.'))}
  ${links(tr('Include http:// or https:// and the port, such as %s.'), '<code>http://192.168.1.10:8096</code>')}</p>
  <label>${esc(tr('Server URL'))}<input name="jellyfinServer" inputmode="url" placeholder="${esc(jellyfinUrl || 'http://192.168.1.10:8096')}" autocomplete="off" autocapitalize="off" spellcheck="false"></label>
  <p class="small">${esc(tr('Leave a field empty to keep what\'s there.'))}</p>
  <button>${esc(tr('Save'))}</button>
</form>`;
}

// (A server found on the network may not be yours, as anything there can answer: so it's shown, to be changed.
// The phone's browser asks for the first two fields; the password may be empty, as an Emby user's can be.)
function embyForm({ server, user = '' }) {
  return `
<form method="post">
  <h2>${esc(tr('Sign In to %s', 'Emby'))}</h2>
  <p>${links(tr('Include http:// or https:// and the port, such as %s.'), '<code>http://192.168.1.10:8096</code>')}</p>
  <label>${esc(tr('Server URL'))}<input name="embyServer" inputmode="url" value="${esc(server)}" required autocomplete="off" autocapitalize="off" spellcheck="false"></label>
  <label>${esc(tr('User name'))}<input name="embyUser" value="${esc(user)}" required autocomplete="username" autocapitalize="off" spellcheck="false"></label>
  <label>${esc(tr('Password'))}<input name="embyPassword" type="password" autocomplete="current-password"></label>
  <p class="small">${esc(tr('Your password goes to this server, unencrypted on your own network. Home+ doesn’t keep it.'))}</p>
  <button>${esc(tr('Sign In'))}</button>
</form>`;
}

// A value in the page's script: JSON, without what would end the script early.
const js = (v) => JSON.stringify(v).replace(/</g, '\\u003c').replace(/\u2028/g, '\\u2028').replace(/\u2029/g, '\\u2029');

// The wallpaper: a picture from the phone. Its script draws the one chosen on a canvas, cut as the TV will show it
// (wallpaper.js: cut, the same function), so what's seen on the phone is what's sent: a JPEG no larger than the
// TV's screen, as the request's body. A photo as the phone keeps it is too big for the TV to open.
function wallpaperForm() {
  const say = {
    unread: tr('This page can’t open that picture. Try another one.'),
    small: tr('That picture is too small for a TV’s screen.'),
    old: tr('This browser can’t prepare the picture. Try another browser.'),
    sending: tr('Sending…'),
    failed: tr('The picture didn’t reach the TV. Is the QR code still on its screen?'),
    saved: tr('Wallpaper saved. It’s on your TV now.'),
    close: tr('You can close this page.')
  };
  return `
<form id="form">
  <h2>${esc(tr('Wallpaper'))}</h2>
  <p>${esc(tr('A picture of your own, shown on your TV behind apps that have no artwork.'))}</p>
  <label>${esc(tr('Your picture'))}<input id="file" type="file" accept="image/*"></label>
  <canvas id="cut" hidden></canvas>
  <p class="small" id="fit" hidden>${esc(tr('Cut to fit the TV’s screen, as shown. It stays on your TV.'))}</p>
  <p id="note"></p>
  <button id="send" type="button" disabled>${esc(tr('Send to TV'))}</button>
  <noscript><p class="err">${esc(tr('This page needs JavaScript, to shrink the picture before it’s sent.'))}</p></noscript>
</form>
<script>(function () {
  var say = ${js(say)}, cut = ${cut.toString()};
  var form = document.getElementById('form'), file = document.getElementById('file'), canvas = document.getElementById('cut');
  var fit = document.getElementById('fit'), note = document.getElementById('note'), send = document.getElementById('send');
  function tell(text, ok) { note.className = ok ? 'ok' : 'err'; note.textContent = text; }
  function ready(on) { send.disabled = !on; canvas.hidden = !on; fit.hidden = !on; }
  file.onchange = function () {
    var chosen = file.files && file.files[0];
    ready(false);
    tell('');
    if (!chosen) return;
    if (!canvas.toBlob || !window.URL || !URL.createObjectURL) return tell(say.old);
    var img = new Image(), at = URL.createObjectURL(chosen);
    img.onerror = function () { URL.revokeObjectURL(at); tell(say.unread); };
    img.onload = function () {
      var c = cut(img.naturalWidth, img.naturalHeight);
      if (c) {
        canvas.width = c.w;
        canvas.height = c.h;
        var ctx = canvas.getContext('2d');
        ctx.imageSmoothingQuality = 'high'; /* (a photo is shrunk to half or less, and a browser's own choice may be its coarsest) */
        ctx.drawImage(img, c.sx, c.sy, c.sw, c.sh, 0, 0, c.w, c.h);
      }
      URL.revokeObjectURL(at);
      if (!c) return tell(say.small);
      ready(true);
    };
    img.src = at;
  };
  function failed(text) { tell(text || say.failed); send.disabled = false; }
  function post(blob) {
    var x = new XMLHttpRequest();
    x.open('POST', location.href);
    x.setRequestHeader('Content-Type', 'image/jpeg');
    x.onload = function () {
      var a = {};
      try { a = JSON.parse(x.responseText) || {}; } catch (e) { /* (not the page's answer) */ }
      if (x.status !== 200 || !a.ok) return failed(a.error);
      while (form.firstChild) form.removeChild(form.firstChild);
      var done = document.createElement('p'), close = document.createElement('p');
      done.className = 'ok';
      done.textContent = say.saved;
      close.textContent = say.close;
      form.appendChild(done);
      form.appendChild(close);
    };
    x.onerror = function () { failed(); };
    x.send(blob);
  }
  send.onclick = function () {
    send.disabled = true;
    tell(say.sending, true);
    canvas.toBlob(function (first) {
      if (!first) return failed();
      if (first.size <= 3000000) return post(first);
      canvas.toBlob(function (smaller) { if (smaller) post(smaller); else failed(); }, 'image/jpeg', 0.7);
    }, 'image/jpeg', 0.9);
  };
})();</script>`;
}

const closing = () => `<p>${esc(tr('You can close this page.'))}</p>`;

function page({ title, notes = [], form }) {
  const note = notes.map((n) => `<p class="${n.ok ? 'ok' : 'err'}">${esc(n.text)}</p>`).join('');
  return `<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>${esc(title)}</title><style>
body{font:16px/1.45 -apple-system,system-ui,sans-serif;background:#111114;color:#eee;margin:0;padding:24px 16px;max-width:560px;margin:auto}
h1{font-size:24px;margin:0 0 8px}h2{font-size:18px;margin:28px 0 4px}h2 span{font-size:13px;font-weight:400;color:#999;margin-left:6px}
a{color:#6cb4ff}p{color:#bbb;margin:6px 0;overflow-wrap:anywhere}code{color:#ddd;word-break:break-all}.small{font-size:13px;color:#888}
label{display:block;margin:12px 0;font-size:14px;color:#ccc}
input{display:block;width:100%;box-sizing:border-box;margin-top:4px;padding:12px;font:15px ui-monospace,monospace;border-radius:10px;border:1px solid #333;background:#1c1c20;color:#fff}
input[type=file]{font:15px -apple-system,system-ui,sans-serif}canvas{display:block;width:100%;margin:16px 0 8px;border-radius:12px}
button{margin-top:20px;width:100%;padding:14px;font-size:17px;font-weight:600;border:0;border-radius:12px;background:#f5f5f7;color:#1c1c1e}
button:disabled{opacity:.4}[hidden]{display:none}
.ok{color:#5ad17a}.err{color:#ff6a5f}
</style></head><body><h1>Home+</h1>${note}${form}</body></html>`;
}

function readForm(req) {
  return new Promise((resolve) => {
    let buf = '', settled = false;
    const done = (raw) => {
      if (settled) return;
      settled = true;
      const p = new URLSearchParams(raw), o = {};
      for (const k of ['tmdbKey', 'traktClientId', 'traktClientSecret', 'youtubeClientId', 'youtubeClientSecret', 'jellyfinServer', 'embyServer', 'embyUser']) o[k] = String(p.get(k) || '').trim();
      o.embyPassword = String(p.get('embyPassword') || ''); /* (a space may be part of it) */
      resolve(o);
    };
    req.setEncoding('utf8');
    req.on('data', (c) => { if (buf.length < 8192) buf += c; });
    req.on('end', () => done(buf));
    req.on('aborted', () => done(''));
    req.on('error', () => done(''));
  });
}

// A picture sent as a request's body: all of it, "large" for one over max (which isn't kept), null if it never
// came whole.
function readPicture(req, max) {
  return new Promise((resolve) => {
    let parts = [], size = 0, settled = false;
    const done = (v) => { if (!settled) { settled = true; resolve(v); } };
    req.on('data', (c) => {
      size += c.length;
      if (size > max) parts = null;
      else if (parts) parts.push(c);
    });
    req.on('end', () => done(parts ? Buffer.concat(parts) : 'large'));
    req.on('aborted', () => done(null));
    req.on('error', () => done(null));
  });
}

module.exports = function createKeysPage({ tmdb, trakt, youtube, jellyfin, emby, wallpaper, log, emit }) {
  let server = null, secret = '', url = '', timer = null;
  let mode = ''; /* what it's open for: the keys, or "emby" (its sign-in), or "wallpaper" (a picture) */
  let embyServer = null; /* opened for Emby: a promise of the address to start from */
  const sockets = new Set(); /* Node 16 (the TV's) has no closeAllConnections: a phone's kept-alive one goes too */

  const jellyfinUrl = () => (jellyfin ? jellyfin.status().serverUrl || '' : '');

  function status() {
    return {
      open: !!server,
      url,
      tmdb: tmdb.status().configured,
      trakt: trakt.status().configured,
      youtube: youtube.status().configured,
      jellyfin: !!jellyfinUrl(),
      emby: emby.status().connected
    };
  }

  function close() {
    clearTimeout(timer);
    if (server) {
      server.close();
      for (const s of sockets) s.destroy();
      sockets.clear();
      log('keys page closed');
    }
    server = embyServer = null;
    secret = url = mode = '';
  }

  // The link works once: the page goes as soon as the phone has its answer, unless the TV opens it again first.
  function closeSoon() {
    clearTimeout(timer);
    timer = setTimeout(close, 500);
  }

  async function handle(req, res) {
    const send = (code, html) => {
      res.writeHead(code, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store', 'Referrer-Policy': 'no-referrer' });
      res.end(html);
    };
    const got = Buffer.from(String(req.url || '').split('?')[0]), want = Buffer.from(`/${secret}`);
    if (!secret || got.length !== want.length || !crypto.timingSafeEqual(got, want)) return send(404, 'Not found');
    /* What's sent may wait seconds for a server's answer. By then the TV may have closed this page, or opened it for
     * something else: that one isn't this request's to close, or to say is done. */
    const mine = secret, was = mode;
    const stillOpen = () => secret === mine && mode === was;
    return was === 'emby' ? signIn(req, send, stillOpen) : was === 'wallpaper' ? picture(req, res, send, stillOpen) : keys(req, send, stillOpen);
  }

  // The wallpaper's page, and the picture its script sends back: kept if it's what that script makes (wallpaper.js
  // looks), and the launcher hears of it from there. The script reads the answer, so it's JSON.
  async function picture(req, res, send, stillOpen) {
    if (req.method !== 'POST') return send(200, page({ title: tr('Home+ Wallpaper'), form: wallpaperForm() }));
    const answer = (code, o) => {
      res.writeHead(code, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store', 'Referrer-Policy': 'no-referrer' });
      res.end(JSON.stringify(o));
    };
    const jpeg = /^image\/jpeg\s*(;|$)/i.test(String(req.headers['content-type'] || ''));
    const body = await readPicture(req, PICTURE_MAX);
    if (!stillOpen()) return send(404, 'Not found');
    if (body === null) return res.end(); /* (it stopped part-way: there's no one to tell) */
    if (!jpeg) return answer(415, { ok: false, error: tr('That isn’t a JPEG picture') });
    if (body === 'large') return answer(413, { ok: false, error: tr('The picture is too large') });
    try {
      wallpaper.save(body);
    } catch (e) {
      log('keys page: picture turned down:', e.message);
      return answer(400, { ok: false, error: shown(e) });
    }
    answer(200, { ok: true });
    closeSoon();
  }

  async function signIn(req, send, stillOpen) {
    const title = tr('Sign In to %s', 'Emby');
    if (req.method !== 'POST') return send(200, page({ title, form: embyForm({ server: await embyServer }) }));
    const f = await readForm(req);
    try {
      await emby.signIn({ url: f.embyServer, user: f.embyUser, password: f.embyPassword }, stillOpen);
    } catch (e) {
      return send(200, page({ title, notes: [{ ok: false, text: shown(e) }], form: embyForm({ server: f.embyServer, user: f.embyUser }) }));
    }
    if (!stillOpen()) return send(404, 'Not found');
    emit('keys');
    send(200, page({ title, notes: [{ ok: true, text: tr('%s connected', 'Emby') }], form: closing() }));
    closeSoon();
  }

  async function keys(req, send, stillOpen) {
    const title = tr('Home+ Keys');
    const form = () => {
      const st = status();
      return keysForm({ tmdbSet: st.tmdb, traktSet: st.trakt, youtubeSet: st.youtube, jellyfinSet: st.jellyfin, jellyfinUrl: jellyfinUrl() });
    };
    if (req.method !== 'POST') return send(200, page({ title, form: form() }));
    const f = await readForm(req), notes = [];
    let failed = false;
    if (f.tmdbKey) {
      try {
        await tmdb.setKey(f.tmdbKey);
        notes.push({ ok: true, text: tr('TMDB key saved.') });
      } catch (e) {
        failed = true;
        notes.push({ ok: false, text: `TMDB: ${shown(e)}` });
      }
    }
    if (f.traktClientId || f.traktClientSecret) {
      if (!f.traktClientId) {
        failed = true;
        notes.push({ ok: false, text: tr('Trakt needs a Client ID.') });
      } else {
        trakt.setup(f.traktClientId, f.traktClientSecret);
        notes.push({ ok: true, text: tr('Trakt saved. On the TV, sign in from Settings → Accounts → Trakt.') });
      }
    }
    if (f.youtubeClientId || f.youtubeClientSecret) {
      try {
        youtube.setup(f.youtubeClientId, f.youtubeClientSecret);
        notes.push({ ok: true, text: tr('YouTube saved. On the TV, sign in from Settings → Accounts → YouTube.') });
      } catch (e) {
        failed = true;
        notes.push({ ok: false, text: `YouTube: ${shown(e)}.` });
      }
    }
    if (f.jellyfinServer && jellyfin) {
      try {
        jellyfin.setServer(f.jellyfinServer);
        notes.push({ ok: true, text: tr('Jellyfin server saved. On the TV, sign in from Settings → Accounts → Jellyfin.') });
      } catch (e) {
        failed = true;
        notes.push({ ok: false, text: `Jellyfin: ${shown(e)}.` });
      }
    }
    if (!notes.length) notes.push({ ok: false, text: tr('Nothing to save: fill in a field first.') });
    const saved = notes.some((n) => n.ok);
    if (saved) {
      log('keys page: saved', notes.filter((n) => n.ok).length);
      if (stillOpen() || !server) emit('keys'); /* (not with another page on screen) */
    }
    const done = saved && !failed;
    send(200, page({ title, notes, form: done ? closing() : form() }));
    if (done && stillOpen()) closeSoon();
  }

  // opens the page (or keeps the one open), for TTL_MS from now: its link, and the QR code's. It's the keys', or
  // ("emby") Emby's sign-in, whose server is looked for while the code is scanned, or ("wallpaper") a picture's.
  function open(wanted) {
    return new Promise((resolve, reject) => {
      const host = process.env.HOMEPLUS_KEYS_HOST || lanAddress(); /* (tests: 127.0.0.1) */
      if (!host) return reject(new Error(tn('The TV isn’t on a network')));
      mode = wanted === 'emby' || (wanted === 'wallpaper' && wallpaper) ? wanted : '';
      embyServer = mode === 'emby' ? emby.suggest().catch((e) => { log('keys page', e.message); return ''; }) : null;
      clearTimeout(timer);
      timer = setTimeout(close, TTL_MS);
      if (server) return resolve(status());
      secret = crypto.randomBytes(16).toString('hex');
      server = http.createServer((req, res) => handle(req, res).catch((e) => { log('keys page error', e.message); res.end(); }));
      server.on('connection', (sock) => {
        sockets.add(sock);
        sock.on('close', () => sockets.delete(sock));
      });
      server.on('error', (e) => { log('keys page', e.message); close(); reject(e); });
      server.listen(Number(process.env.HOMEPLUS_KEYS_PORT) || 0, '0.0.0.0', () => {
        url = `http://${host}:${server.address().port}/${secret}`;
        log('keys page open on port', server.address().port);
        resolve(status());
      });
    });
  }

  function qrPng() {
    return url ? qr.png(url, 10) : null;
  }

  return { open, close, status, qrPng };
};
