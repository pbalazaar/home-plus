/* A stand-in for Stremio Origin's receiver (its src/core/cast.c), for the tests and the preview: the WebSocket its phone
 * remote uses, on 127.0.0.1. As the app's: a client's frames must be masked or it's dropped; {"t":"pair"} puts a code on
 * "its screen" (code: CODE here), and that code, from the same connection, gets a token; three wrong codes lock pairing
 * for a minute; "hello" with a token it gave gets "ready", any other "denied" and the connection closed; after hello it
 * says "state" as the app does (idle, then "choosing" with the title's id when "playbest" names one). Every message is
 * in .got. pingMs: it pings that often (the app: after 20 s of quiet); .pongs counts the answers. Written for Node 8. */
'use strict';

const net = require('net');
const crypto = require('crypto');

const GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
const CODE = '4821';

const frame = (op, s) => {
  const d = Buffer.from(s);
  return Buffer.concat([d.length < 126 ? Buffer.from([0x80 | op, d.length]) : Buffer.from([0x80 | op, 126, d.length >> 8, d.length & 255]), d]);
};

module.exports = function standIn({ tokens = [], pingMs = 0 } = {}) {
  const rx = { CODE, got: [], tokens: tokens.slice(), pongs: 0, phones: 0, pairing: null, wrong: 0, lockedUntil: 0, port: 0 };
  const clients = new Set();
  const say = (c, o) => { if (!c.sock.destroyed) c.sock.write(frame(1, JSON.stringify(o))); };

  function message(c, m) {
    rx.got.push(m);
    if (m.t === 'pair') {
      if (Date.now() < rx.lockedUntil) return say(c, { t: 'error', msg: 'locked' });
      if (!m.code) {
        rx.pairing = c;
        rx.wrong = 0;
        return;
      }
      if (rx.pairing === c && m.code === CODE) {
        const token = crypto.randomBytes(16).toString('hex');
        rx.tokens.unshift(token);
        rx.pairing = null;
        return say(c, { t: 'paired', token });
      }
      if (++rx.wrong >= 3) {
        rx.lockedUntil = Date.now() + 60000;
        rx.pairing = null;
        rx.wrong = 0;
        return say(c, { t: 'error', msg: 'locked' });
      }
      return say(c, { t: 'error', msg: 'wrong code' });
    }
    if (m.t === 'hello') {
      if (rx.tokens.indexOf(m.token) < 0) {
        say(c, { t: 'denied' });
        return c.sock.end();
      }
      c.auth = true;
      rx.phones++;
      say(c, { t: 'ready', name: 'LG C3', caps: ['best'] });
      return say(c, { t: 'state', s: 'idle', pos: 0, dur: 0, title: '' });
    }
    if (!c.auth) return;
    if (m.t === 'playbest') {
      const meta = m.meta || {};
      if (!meta.id) return say(c, { t: 'error', msg: 'no id' });
      say(c, { t: 'state', s: 'choosing', pos: 0, dur: 0, title: m.title, type: meta.type, id: meta.id, vid: meta.vid });
    }
  }

  /* RFC 6455 as the app reads it: whole frames, masked */
  function frames(c) {
    while (c.buf.length >= 2) {
      const b = c.buf;
      let n = b[1] & 127, at = 2;
      if (n === 126) {
        if (b.length < 4) return;
        n = b.readUInt16BE(2);
        at = 4;
      }
      if (!(b[1] & 128)) return c.sock.destroy(); /* (an unmasked frame: dropped, as the app drops it) */
      if (b.length < at + 4 + n) return;
      const mask = b.slice(at, at + 4), data = Buffer.alloc(n);
      for (let i = 0; i < n; i++) data[i] = b[at + 4 + i] ^ mask[i & 3];
      c.buf = b.slice(at + 4 + n);
      const op = b[0] & 15;
      if (op === 10) rx.pongs++;
      else if (op === 8) return c.sock.end(frame(8, ''));
      else if (op === 1) {
        let m = null;
        try { m = JSON.parse(data.toString('utf8')); } catch (e) { /* not JSON: ignored, as the app does */ }
        if (m) message(c, m);
      }
    }
  }

  const server = net.createServer((sock) => {
    const c = { sock, ws: false, auth: false, buf: Buffer.alloc(0) };
    clients.add(c);
    sock.on('data', (d) => {
      c.buf = Buffer.concat([c.buf, d]);
      if (!c.ws) {
        const end = c.buf.indexOf('\r\n\r\n');
        if (end < 0) return;
        const head = c.buf.slice(0, end).toString('latin1');
        c.buf = c.buf.slice(end + 4);
        const key = /Sec-WebSocket-Key: *([^\r\n ]+)/i.exec(head);
        if (!/^GET /.test(head) || !/Upgrade: *websocket/i.test(head) || !/Sec-WebSocket-Version: *13/i.test(head) || !key) {
          return sock.end('HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n');
        }
        const accept = crypto.createHash('sha1').update(key[1] + GUID).digest('base64');
        sock.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
        c.ws = true;
      }
      frames(c);
    });
    sock.on('error', () => {});
    sock.on('close', () => {
      clients.delete(c);
      if (c.auth) rx.phones--;
      if (rx.pairing === c) rx.pairing = null;
    });
  });
  let pinger = null;

  rx.listen = (port = 0) => new Promise((resolve) => server.listen(port, '127.0.0.1', () => {
    rx.port = server.address().port;
    if (pingMs) pinger = setInterval(() => clients.forEach((c) => { if (c.ws && !c.sock.destroyed) c.sock.write(frame(9, '')); }), pingMs);
    resolve(rx);
  }));
  /* the app closes: every connection goes, and nothing answers until listen() again */
  rx.close = () => new Promise((resolve) => {
    clearInterval(pinger);
    clients.forEach((c) => c.sock.destroy());
    server.close(() => resolve());
  });
  return rx;
};
