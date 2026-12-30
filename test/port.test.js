/* The service's port is someone else's as it starts (the service before it, still ending; the old Home+'s): it listens once
 * the port is free, without being started again. On the real service. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const net = require('net');
const os = require('os');
const path = require('path');
const http = require('http');
const { spawn } = require('child_process');
const { until } = require('./helpers');

const ROOT = path.join(__dirname, '..');

test('a port that was taken is listened on once it\'s free', async (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-port-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  const other = net.createServer((s) => s.destroy());
  await new Promise((resolve) => other.listen(0, '127.0.0.1', resolve));
  const port = other.address().port, log = path.join(dir, 'service.log'), tokenFile = path.join(dir, 'api-token');
  const said = (what) => fs.existsSync(log) && fs.readFileSync(log, 'utf8').includes(what);
  /* (not startService(): it stops one whose port is taken) */
  const child = spawn(process.execPath, [path.join(ROOT, 'tools/native-preview/harness.js'), dir, path.join(ROOT, 'service')], {
    env: Object.assign({}, process.env, { HOMEPLUS_CONFIG_DIR: path.join(dir, 'config'), HOMEPLUS_TOKEN_FILE: tokenFile,
      HOMEPLUS_LOG: log, HOMEPLUS_PORT: String(port), HOMEPLUS_PREVIEW: '1' }),
    stdio: 'ignore'
  });
  t.after(async () => {
    if (child.exitCode === null) await new Promise((resolve) => { child.once('exit', resolve); child.kill(); });
    other.close();
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  });
  await until(() => said('image server error listen'), 10000, 'the service to find its port taken');
  fs.writeFileSync(tokenFile, 'the other one\'s');
  await new Promise((resolve) => other.close(resolve));
  await until(() => said(`listening on ${port}`), 10000, 'the service to listen');
  const status = await new Promise((resolve, reject) => {
    http.get({ host: '127.0.0.1', port, path: '/api/prefs', headers: { 'X-Homeplus-Token': fs.readFileSync(tokenFile, 'utf8').trim() } },
      (res) => { res.resume(); resolve(res.statusCode); }).on('error', reject);
  });
  assert.equal(status, 200, 'the token in the file is its own again');
});
