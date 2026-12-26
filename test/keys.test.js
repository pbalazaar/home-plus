/* homeplus-key (service/src/homeplus_key.c), which LG Input Hook's binds run as root: it reads the API token from its
 * file, and never has it on its command line, where any process on the TV could read it (/proc/<pid>/cmdline). Run here
 * against a stand-in for the service; test/setup.test.js has it with the real one. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn, spawnSync } = require('child_process');
const { mockServer } = require('./helpers');

const PROGRAM = path.join(__dirname, '..', 'service', 'build', process.platform, 'homeplus-key');
const TOKEN = 'f00dfeedf00dfeedf00dfeedf00dfeed';

const commandLine = (pid) => (process.platform === 'linux'
  ? fs.readFileSync(`/proc/${pid}/cmdline`, 'utf8').split('\0').join(' ')
  : spawnSync('ps', ['-ww', '-o', 'args=', '-p', String(pid)], { encoding: 'utf8' }).stdout).trim();

for (const key of ['home', 'settings', 'input']) {
  test(`keys: homeplus-key ${key} sends the key and the token, and not on its command line`, { skip: process.platform === 'win32' }, async () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-keys-'));
    let program, line; /* what's seen of it while it waits for its answer */
    const svc = await mockServer(() => { line = commandLine(program.pid); return { json: { returnValue: true } }; });
    try {
      fs.writeFileSync(path.join(dir, 'api-token'), `${TOKEN}\n`);
      program = spawn(PROGRAM, [key], { stdio: 'ignore', env: Object.assign({}, process.env,
        { HOMEPLUS_PORT: new URL(svc.base).port, HOMEPLUS_TOKEN_FILE: path.join(dir, 'api-token') }) });
      assert.equal(await new Promise((resolve) => program.on('close', resolve)), 0);
      assert.equal(svc.hits.length, 1);
      assert.equal(svc.hits[0].method, 'POST');
      assert.equal(svc.hits[0].path, '/api/key');
      assert.equal(svc.hits[0].headers['x-homeplus-token'], TOKEN);
      assert.deepEqual(JSON.parse(svc.hits[0].body), { key });
      assert.equal(line, `${PROGRAM} ${key}`);
    } finally {
      await svc.close();
      fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
    }
  });
}
