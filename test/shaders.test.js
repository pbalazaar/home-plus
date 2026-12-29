/* The launcher's shader programs, kept for its next start (POST /api/shaders): the service writes the file as it came, where
 * the launcher reads it, and nothing that can't be one. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const http = require('http');
const os = require('os');
const path = require('path');
const { startService } = require('./helpers');

test('the shader programs are kept as they came', async (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-shaders-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  const file = path.join(dir, 'shaders.bin');
  const svc = await startService(dir, { HOMEPLUS_SHADERS_FILE: file });
  t.after(async () => {
    await svc.stop();
    fs.rmSync(dir, { recursive: true, force: true });
  });
  const send = (data, token = svc.token, to = '/api/shaders') => new Promise((resolve, reject) => {
    const req = http.request({ host: '127.0.0.1', port: svc.port, path: to, method: 'POST',
      headers: { 'X-Homeplus-Token': token, 'Content-Length': data.length } }, (res) => {
      res.resume();
      res.on('end', () => resolve(res.statusCode));
    });
    req.on('error', reject);
    req.end(data);
  });
  /* every byte there is, zeros included, and more than the 64 KB of any other request */
  const programs = (size) => Buffer.concat([Buffer.from('HPSP'), Buffer.alloc(size - 4, Buffer.from(Array.from({ length: 256 }, (_, i) => i)))]);

  const first = programs(300000);
  assert.equal(await send(first), 200);
  assert.ok(fs.readFileSync(file).equals(first));
  assert.equal(fs.statSync(file).mode & 0o777, 0o644); /* (the launcher isn't root) */

  assert.equal(await send(programs(1000), 'not the token'), 403);
  assert.equal(await send(Buffer.from('{}')), 400);
  assert.equal(await send(Buffer.alloc(0)), 400);
  assert.equal(await send(programs(1024 * 1024 + 1)), 413);
  assert.ok(fs.readFileSync(file).equals(first), 'none of those is kept');

  const second = programs(1024 * 1024); /* the largest */
  assert.equal(await send(second), 200);
  assert.ok(fs.readFileSync(file).equals(second));
  assert.deepEqual(fs.readdirSync(dir).filter((f) => f.startsWith('shaders')), ['shaders.bin']);

  /* the others' limit is what it was: a layout this long is read as none */
  assert.equal(await send(Buffer.from(JSON.stringify({ order: ['x'.repeat(70000)], hidden: [] })), svc.token, '/api/layout'), 200);
  assert.deepEqual((await svc.call('GET', '/api/layout')).json.order, []);
});
