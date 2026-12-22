/* A service that crashed starts itself again (service/src/crash.c): the Home button is its own, and webOS starts a
 * service only when something asks for it. The real service, sent the signal a bad pointer would send it. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, until } = require('./helpers');

const ROOT = path.join(__dirname, '..');
const PROGRAM = process.env.HOMEPLUS_SERVICE_BIN || path.join(ROOT, 'service', 'build', process.platform, 'homeplus-service');

test('crash: the service is back at once, the same process, and its log\'s end says what happened', async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-crash-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  const pidFile = path.join(dir, 'pid'), start = path.join(dir, 'start.sh');
  fs.writeFileSync(start, `#!/bin/sh\necho $$ > '${pidFile}'\nexec '${PROGRAM}'\n`, { mode: 0o755 });
  const s = await startService(dir, { HOMEPLUS_SERVICE_BIN: start });
  const read = (f) => fs.readFileSync(path.join(dir, f), 'utf8');
  try {
    const before = s.token;
    process.kill(Number(read('pid')), 'SIGSEGV');
    await until(() => read('service.log').includes(`image server listening on ${s.port}\n`) && read('api-token').trim() !== before,
      8000, 'the service to come back');
    assert.match(read('service.log.1'), /\ncrashed: signal 11, address 0x[0-9a-f]+[^\n]*\n$/);
    assert.match(read('service.log'), / started again after a crash \(1 in a row\): /);
    assert.equal((await s.call('GET', '/api/prefs')).status, 403, 'the token of the start before is no good');
    s.token = read('api-token').trim();
    assert.equal((await s.call('GET', '/api/prefs')).status, 200);
    process.kill(Number(read('pid')), 0); /* (throws if it's another process now) */
  } finally {
    await s.stop();
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
  }
});
