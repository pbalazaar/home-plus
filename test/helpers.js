/* Helpers for Home+'s tests (Node's built-in test runner, no dependencies).
 * Nothing in test/ ships to the TV: tools/build.mjs packages the service and native/ only. */
'use strict';

const fs = require('fs');
const http = require('http');
const net = require('net');
const path = require('path');
const { spawn } = require('child_process');
const { URL } = require('url');

const ROOT = path.join(__dirname, '..');

/* A local HTTP server standing in for an online service. route(req, url, body) returns
 * { status, json } or { status, body, type } (either with headers too), { hang: true } to never
 * answer, { cut: text } to send only text of a longer reply and then hang up, or nothing for a 404.
 * Every request is recorded in .hits. */
async function mockServer(route) {
  const hits = [];
  const server = http.createServer((req, res) => {
    let body = '';
    req.on('data', (c) => { body += c; });
    req.on('end', async () => {
      const url = new URL(req.url, 'http://127.0.0.1');
      hits.push({ method: req.method, path: url.pathname, query: url.searchParams, headers: req.headers, body });
      const r = (await route(req, url, body)) || { status: 404, json: {} };
      if (r.hang) return;
      if (r.cut !== undefined) { /* it says 100 bytes more are coming, and closes the connection instead */
        res.writeHead(200, { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(r.cut) + 100 });
        res.write(r.cut);
        setTimeout(() => res.destroy(), 50);
        return;
      }
      res.writeHead(r.status || 200, Object.assign({ 'Content-Type': r.type || 'application/json' }, r.headers));
      res.end(r.json !== undefined ? JSON.stringify(r.json) : r.body || '');
    });
  });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  server.unref(); /* a test that fails before it closes this one still ends, and says so */
  return {
    base: `http://127.0.0.1:${server.address().port}`,
    hits,
    close: () => new Promise((resolve) => {
      server.close(resolve);
      server.closeAllConnections();
    })
  };
}

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/* Waits until check() is true, polling every 50 ms; fails after ms. */
async function until(check, ms = 8000, what = 'condition') {
  const end = Date.now() + ms;
  while (!(await check())) {
    if (Date.now() > end) throw new Error(`timed out waiting for ${what}`);
    await sleep(50);
  }
}

/* What a log of the harness's (a JSON text a line) has so far; none: nothing. It may be being written to: a line that has no
 * end yet isn't read (half of one that crosses a page of the file can be seen for a moment). */
function jsonLines(file) {
  const text = fs.existsSync(file) ? fs.readFileSync(file, 'utf8') : '';
  return text.slice(0, text.lastIndexOf('\n') + 1).split('\n').filter(Boolean).map((line) => JSON.parse(line));
}

function freePort() {
  return new Promise((resolve) => {
    const s = net.createServer().listen(0, '127.0.0.1', () => {
      const p = s.address().port;
      s.close(() => resolve(p));
    });
  });
}

/* What the service has logged, once its log is a file (a test may put a link or a FIFO at its name first) */
function logged(file) {
  try { return fs.lstatSync(file).isFile() ? fs.readFileSync(file, 'utf8') : ''; } catch (e) { return ''; }
}

/* The real service (`make -C service`, or HOMEPLUS_SERVICE_BIN's) on the preview harness's stand-in webOS
 * (tools/native-preview/harness.js; dir holds its apps.txt and pictures), on a port of its own, with its
 * config in dir/config and its log in dir/service.log, so no root is needed; env adds HOMEPLUS_* settings.
 * Resolves once it answers (and has heard which app is in front, when env names one:
 * HOMEPLUS_PREVIEW_FOREGROUND), with call() for requests as the launcher makes them (token, Host 127.0.0.1)
 * unless told otherwise, and stop().
 * Test files run in parallel: another's service or server can take the port freePort() found before
 * this one listens on it. The service then only logs that it couldn't (on the TV, the old Home+'s
 * service has its port), and is started again on another port. env.HOMEPLUS_PORT: that port, as the
 * TV's is always the same (a service started again on the one an earlier start had). */
async function startService(dir, env = {}) {
  const logFile = env.HOMEPLUS_LOG || path.join(dir, 'service.log');
  for (let tries = 1; ; tries++) {
    try {
      return await launch(dir, env, logFile);
    } catch (e) {
      if (!e.taken || tries === 3) throw e; /* (three in a row isn't chance) */
    }
  }
}

/* One try at startService. The service is asked whether it's up only once its log says it listens:
 * till then, whoever has its port would answer. With an app in front (HOMEPLUS_PREVIEW_FOREGROUND), its
 * log must then say it has heard so too: the stand-in webOS tells it as it starts, and a test's first
 * request could come before that, to a service that thinks no app is in front (an OK on a Stremio card is
 * then given up as superseded, when Home+ "comes" to the front after it). */
async function launch(dir, env, logFile) {
  const port = env.HOMEPLUS_PORT ? Number(env.HOMEPLUS_PORT) : await freePort();
  const front = env.HOMEPLUS_PREVIEW_FOREGROUND;
  const child = spawn(process.execPath,
    [path.join(ROOT, 'tools/native-preview/harness.js'), dir, path.join(ROOT, 'service')], {
      env: Object.assign({}, process.env, {
        HOMEPLUS_CONFIG_DIR: path.join(dir, 'config'),
        HOMEPLUS_TOKEN_FILE: path.join(dir, 'api-token'),
        HOMEPLUS_LOG: logFile,
        HOMEPLUS_PORT: String(port),
        HOMEPLUS_PREVIEW: '1'
      }, env),
      stdio: ['ignore', 'pipe', 'pipe']
    });
  let output = '';
  child.stdout.on('data', (d) => { output += d; });
  child.stderr.on('data', (d) => { output += d; });
  const stopped = () => child.exitCode !== null || child.signalCode !== null; /* (killed: no exit code) */
  const svc = {
    port,
    token: '',
    call(method, p, { body, headers = {}, auth = true } = {}) {
      return new Promise((resolve, reject) => {
        const data = body === undefined ? '' : JSON.stringify(body);
        const h = Object.assign(auth ? { 'X-Homeplus-Token': svc.token } : {}, data ? { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(data) } : {}, headers);
        const req = http.request({ host: '127.0.0.1', port, path: p, method, headers: h }, (res) => {
          let buf = '';
          res.on('data', (c) => { buf += c; });
          res.on('end', () => {
            let json = null;
            try { json = JSON.parse(buf); } catch (e) { /* not JSON */ }
            resolve({ status: res.statusCode, json });
          });
        });
        req.on('error', reject);
        req.end(data || undefined);
      });
    },
    async stop() {
      if (stopped()) return;
      const gone = new Promise((resolve) => child.once('exit', resolve)); /* (it goes once the service has) */
      child.kill();
      await gone;
    }
  };
  let taken = false;
  await until(async () => {
    const log = logged(logFile);
    /* (the line ends with the port: the try before this one leaves its own until this service empties the log) */
    if (new RegExp(`image server error .*:${port}$`, 'm').test(log)) {
      taken = true;
      throw new Error(`port ${port} was taken`);
    }
    if (stopped()) throw new Error(`the service stopped (${child.signalCode || `exit code ${child.exitCode}`})`);
    if (!log.includes(`image server listening on ${port}\n`)) return false;
    try {
      if ((await svc.call('GET', '/api/status', { auth: false })).status !== 200) return false;
    } catch (e) {
      return false;
    }
    /* (its log read again: the service that answered emptied it as it started, so the line is its own) */
    return !front || logged(logFile).includes(` foreground - -> ${front}\n`);
  }, 15000, 'the service to start').catch(async (e) => {
    await svc.stop();
    const error = new Error(`${e.message}. Its output:\n${output}\nIts log:\n${logged(logFile)}`);
    if (taken) error.taken = true; /* (startService tries another port) */
    throw error;
  });
  svc.token = fs.readFileSync(path.join(dir, 'api-token'), 'utf8').trim();
  return svc;
}

/* A JPEG as far as its header goes: w x h, with a frame header of that marker (0xc0: baseline), so many parts
 * of so many bits, and some picture data. No decoder would show it: the service has none, and reads no further. */
function jpeg(w, h, { marker = 0xc0, parts = 3, bits = 8, fill = 64, end = [0xff, 0xd9] } = {}) {
  const frame = Buffer.alloc(8 + parts * 3);
  frame.writeUInt16BE(frame.length, 0);
  frame[2] = bits;
  frame.writeUInt16BE(h, 3);
  frame.writeUInt16BE(w, 5);
  frame[7] = parts;
  return Buffer.concat([
    Buffer.from([0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10]), Buffer.from('JFIF\0\x01\x01\0\0\x01\0\x01\0\0', 'latin1'),
    Buffer.from([0xff, marker]), frame,
    Buffer.from([0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3f, 0x00]), Buffer.alloc(fill, 0x55),
    Buffer.from(end)
  ]);
}

/* A request as a phone's browser makes it (no token: the page's address is its key) */
function ask(url, { method = 'GET', body, type, token } = {}) {
  return new Promise((resolve, reject) => {
    const headers = Object.assign({}, type ? { 'Content-Type': type } : {}, body ? { 'Content-Length': body.length } : {}, token ? { 'X-Homeplus-Token': token } : {});
    const req = http.request(url, { method, headers }, (res) => {
      const parts = [];
      res.on('data', (c) => parts.push(c));
      res.on('end', () => {
        const raw = Buffer.concat(parts);
        let json = null;
        try { json = JSON.parse(raw.toString('utf8')); } catch (e) { /* not JSON */ }
        resolve({ status: res.statusCode, type: res.headers['content-type'] || '', raw, html: raw.toString('utf8'), json });
      });
    });
    req.on('error', reject);
    req.end(body || undefined);
  });
}

module.exports = { mockServer, sleep, until, jsonLines, startService, jpeg, ask };
