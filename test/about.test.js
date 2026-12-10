/* Settings → About's QR codes: Home+'s page on GitHub and the form for a compatibility report, drawn by the service
 * for the launcher's sheets. The two addresses are the service's own: a caller names one, and nothing it sends is
 * encoded. The module by itself, then the real service over its API. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const zlib = require('zlib');
const { startService } = require('./helpers');
const { rmSync } = require('../service/remove');
const qr = require('../service/qr');
const createAbout = require('../service/about');

const PROJECT = 'https://github.com/pbalazaar/home-plus';
const report = (version) => `${PROJECT}/issues/new?template=compatibility.yml&version=${version}`;
const translation = (tag, version) => `${PROJECT}/issues/new?template=translation.yml&language=${tag}&version=${version}`;
const VERSION = require('../service/package.json').version;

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

/* A PNG's picture: its header and its pixels as they were before deflate. What the API sends is compared by these, not
 * byte for byte: the service's Node packed it, and Node 8 to 16 (zlib 1.2.11) don't pack as Node 18 and later do
 * (Home+'s page is 3172 bytes from the one and 2978 from the other), while the tests' Node is CI's 22 */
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

test.before(async () => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-about-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  svc = await startService(dir);
});

test.after(async () => {
  if (svc) await svc.stop();
  rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('about: the codes are Home+\'s page, the compatibility report, and the translation form', () => {
  const about = createAbout({ version: '1.2.3', language: () => 'de' });
  assert.ok(about.qrPng('project').equals(qr.png(PROJECT, 10)));
  assert.ok(about.qrPng('report').equals(qr.png(report('1.2.3'), 10)));
  assert.ok(about.qrPng('translation').equals(qr.png(translation('de', '1.2.3'), 10)));
  assert.ok(!qr.png(PROJECT, 10).equals(qr.png(`${PROJECT}/`, 10)), 'another address is another picture');
});

test('about: the codes are the sizes the launcher\'s cards are for', () => {
  assert.equal(qr.encode(PROJECT).length, 29, 'version 3: on the 360 px card');
  /* (to version 6, 106 bytes, a module is as big on the report's 420 px card as on the keys page's) */
  assert.equal(qr.encode(report(VERSION)).length, 41, 'version 6: on the 420 px card');
  assert.equal(createAbout({ version: VERSION }).qrPng('report').readUInt32BE(16), (41 + 8) * 10, 'with its 4-module margin');
});

test('about: the version is one value in the link, whatever it is', () => {
  const png = createAbout({ version: '1.0&title=x #y' }).qrPng('report');
  assert.ok(png.equals(qr.png(report('1.0%26title%3Dx%20%23y'), 10)));
});

test('about: no other name gets a code', () => {
  const about = createAbout({ version: '1.2.3' });
  for (const name of ['', 'keys', 'Project', 'project ', 'report/', '__proto__', 'constructor', 'toString', 'hasOwnProperty',
    PROJECT, 'https://example.com', undefined, null, 0]) {
    assert.equal(about.qrPng(name), null, `"${String(name)}"`);
  }
});

test('about: the report\'s form is the one the link names, with a field for the version', () => {
  const form = fs.readFileSync(path.join(__dirname, '..', '.github', 'ISSUE_TEMPLATE', 'compatibility.yml'), 'utf8');
  assert.match(form, /^ {2}- type: input\r?\n {4}id: version\r?$/m, 'GitHub fills a field from the parameter named for its id');
  const trans = fs.readFileSync(path.join(__dirname, '..', '.github', 'ISSUE_TEMPLATE', 'translation.yml'), 'utf8');
  assert.match(trans, /^ {2}- type: input\r?\n {4}id: language\r?$/m, 'translation form fills language');
  assert.match(trans, /^ {2}- type: input\r?\n {4}id: version\r?$/m, 'translation form fills version');
});

test('about api: each code is the picture of its address', async () => {
  const project = await ask('/api/about/qr/project');
  assert.deepEqual([project.status, project.type], [200, 'image/png']);
  assert.ok(picture(project.body).equals(picture(qr.png(PROJECT, 10))));
  const form = await ask('/api/about/qr/report');
  assert.deepEqual([form.status, form.type], [200, 'image/png']);
  assert.ok(picture(form.body).equals(picture(qr.png(report(VERSION), 10))), 'with the service\'s own version');
  assert.ok(!picture(form.body).equals(picture(project.body)), 'and the two are two pictures');
  const trans = await ask('/api/about/qr/translation');
  assert.deepEqual([trans.status, trans.type], [200, 'image/png']);
  assert.ok(picture(trans.body).equals(picture(qr.png(translation('en', VERSION), 10))), 'with the active language and version');
});

test('about api: nothing a caller sends is encoded', async () => {
  const project = picture(qr.png(PROJECT, 10)), form = picture(qr.png(report(VERSION), 10));
  for (const p of ['/api/about/qr/project?text=https://example.com', '/api/about/qr/project?url=https%3A%2F%2Fexample.com&version=9']) {
    assert.ok(picture((await ask(p)).body).equals(project), p);
  }
  assert.ok(picture((await ask('/api/about/qr/report?version=9.9.9&template=bug_report.yml')).body).equals(form));
  const posted = await ask('/api/about/qr/project', { method: 'POST', body: JSON.stringify({ text: 'https://example.com', url: 'https://example.com' }) });
  assert.ok(picture(posted.body).equals(project), 'nor what\'s posted');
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
