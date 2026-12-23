/* Settings → About's QR codes: Home+'s page on GitHub and the forms for a report, drawn by the service for the
 * launcher's sheets. The addresses are the service's own: a caller names one, and nothing it sends is encoded. The
 * real service over its API; the module's own tests are in service/test/about_test.c. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const zlib = require('zlib');
const { startService } = require('./helpers');

const PROJECT = 'https://github.com/pbalazaar/home-plus';
const report = (version) => `${PROJECT}/issues/new?template=compatibility.yml&version=${version}`;
const translation = (tag, version) => `${PROJECT}/issues/new?template=translation.yml&language=${tag}&version=${version}`;
const VERSION = require('../native/appinfo.json').version;

let svc, dir;

/* an answer's bytes (helpers' call() keeps only JSON) */
function ask(p, { method = 'GET', body = '', token = svc.token } = {}) {
  return new Promise((resolve, reject) => {
    const headers = Object.assign(token ? { 'X-Homeplus-Token': token } : {},
      body ? { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) } : {});
    const req = http.request({ host: '127.0.0.1', port: svc.port, path: p, method, headers }, (res) => {
      const parts = [];
      res.on('data', (c) => parts.push(c));
      res.on('end', () => resolve({ status: res.statusCode, type: res.headers['content-type'], body: Buffer.concat(parts) }));
    });
    req.on('error', reject);
    req.end(body || undefined);
  });
}

/* A PNG's picture: its header and its pixels as they were before deflate */
function picture(png) {
  assert.equal(png.readUInt32BE(0), 0x89504e47, 'a PNG');
  const parts = [];
  let header = null;
  for (let at = 8; at < png.length;) {
    const size = png.readUInt32BE(at), type = png.toString('latin1', at + 4, at + 8), data = png.slice(at + 8, at + 8 + size);
    if (type === 'IHDR') header = data;
    if (type === 'IDAT') parts.push(data);
    at += 12 + size;
  }
  assert.ok(header && parts.length, 'with a header and pixels');
  return Buffer.concat([header, zlib.inflateSync(Buffer.concat(parts))]);
}

/* A code's text, read from its picture as a phone reads it: 10 px to a module and a margin of 4, level M, byte mode,
 * versions 1 to 9 (Home+'s addresses are within them) */
const BLOCKS = [[16], [28], [44], [32, 32], [43, 43], [27, 27, 27, 27], [31, 31, 31, 31], [38, 38, 39, 39], [36, 36, 36, 37, 37]];
const ALIGN = [[], [6, 18], [6, 22], [6, 26], [6, 30], [6, 34], [6, 22, 38], [6, 24, 42], [6, 26, 46]];
const MASKS = [(x, y) => (x + y) % 2, (x, y) => y % 2, (x) => x % 3, (x, y) => (x + y) % 3,
  (x, y) => (Math.floor(x / 3) + Math.floor(y / 2)) % 2, (x, y) => x * y % 2 + x * y % 3,
  (x, y) => (x * y % 2 + x * y % 3) % 2, (x, y) => ((x + y) % 2 + x * y % 3) % 2];
function textOf(png) {
  const pic = picture(png), width = pic.readUInt32BE(0), n = width / 10 - 8, version = (n - 17) / 4;
  const dark = (x, y) => (pic[13 + (y * 10 + 45) * (width + 1) + 1 + x * 10 + 45] < 128 ? 1 : 0);
  /* the level and the mask are in the format bits beside the top left finder */
  const FORMAT = [[8, 0], [8, 1], [8, 2], [8, 3], [8, 4], [8, 5], [8, 7], [8, 8], [7, 8], [5, 8], [4, 8], [3, 8], [2, 8], [1, 8], [0, 8]];
  const format = FORMAT.reduce((f, [x, y], i) => f | (dark(x, y) << i), 0) ^ 0x5412, mask = MASKS[(format >> 10) & 7];
  assert.equal(format >> 13, 0, 'level M');
  const near = (x, c) => Math.abs(x - c) <= 2;
  const fixed = (x, y) => (x < 9 && y < 9) || (x >= n - 8 && y < 9) || (x < 9 && y >= n - 8) || x === 6 || y === 6 ||
    (version >= 7 && ((x >= n - 11 && y < 6) || (y >= n - 11 && x < 6))) ||
    ALIGN[version - 1].some((cx) => ALIGN[version - 1].some((cy) => near(x, cx) && near(y, cy) &&
      !(cx === 6 && cy === 6) && !(cx === 6 && cy === n - 7) && !(cx === n - 7 && cy === 6)));
  const bits = []; /* two columns at a time from the right, up and down in turn */
  for (let right = n - 1, up = true; right > 0; right -= 2, up = !up) {
    if (right === 6) right = 5;
    for (let i = 0; i < n; i++) {
      const y = up ? n - 1 - i : i;
      for (const x of [right, right - 1]) if (!fixed(x, y)) bits.push(dark(x, y) ^ (mask(x, y) === 0 ? 1 : 0));
    }
  }
  const lengths = BLOCKS[version - 1], blocks = lengths.map(() => []);
  for (let i = 0, k = 0; i < Math.max(...lengths); i++) {
    lengths.forEach((length, b) => { if (i < length) blocks[b].push(parseInt(bits.slice(8 * k, 8 * k++ + 8).join(''), 2)); });
  }
  const data = [].concat(...blocks);
  assert.equal(data[0] >> 4, 4, 'byte mode');
  const length = ((data[0] & 15) << 4) | (data[1] >> 4);
  return Buffer.from(Array.from({ length }, (v, i) => ((data[i + 1] & 15) << 4) | (data[i + 2] >> 4))).toString();
}

test.before(async () => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-about-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  svc = await startService(dir);
});

test.after(async () => {
  if (svc) await svc.stop();
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('about api: each code is the picture of its address', async () => {
  const project = await ask('/api/about/qr/project');
  assert.deepEqual([project.status, project.type], [200, 'image/png']);
  assert.equal(textOf(project.body), PROJECT);
  const form = await ask('/api/about/qr/report');
  assert.deepEqual([form.status, form.type], [200, 'image/png']);
  assert.equal(textOf(form.body), report(VERSION), 'with the service\'s own version');
  const trans = await ask('/api/about/qr/translation');
  assert.deepEqual([trans.status, trans.type], [200, 'image/png']);
  assert.equal(textOf(trans.body), translation('en', VERSION), 'with the active language and version');
});

test('about api: nothing a caller sends is encoded', async () => {
  for (const p of ['/api/about/qr/project?text=https://example.com', '/api/about/qr/project?url=https%3A%2F%2Fexample.com&version=9']) {
    assert.equal(textOf((await ask(p)).body), PROJECT, p);
  }
  assert.equal(textOf((await ask('/api/about/qr/report?version=9.9.9&template=bug_report.yml')).body), report(VERSION));
  const posted = await ask('/api/about/qr/project', { method: 'POST', body: JSON.stringify({ text: 'https://example.com', url: 'https://example.com' }) });
  assert.equal(textOf(posted.body), PROJECT, 'nor what\'s posted');
});

test('about api: any other name is not found', async () => {
  for (const p of ['/api/about/qr/keys', '/api/about/qr/__proto__', '/api/about/qr/constructor', '/api/about/qr/%70roject',
    '/api/about/qr/https%3A%2F%2Fexample.com', '/api/about/qr/project/x', '/api/about/qr/', '/api/about/qr', '/api/about']) {
    const r = await ask(p);
    assert.equal(r.status, 404, p);
    assert.ok(!/^image\//.test(String(r.type)), p);
  }
});

test('about api: only the launcher gets them', async () => {
  assert.equal((await ask('/api/about/qr/project', { token: '' })).status, 403);
});
