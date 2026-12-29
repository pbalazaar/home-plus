'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs'), os = require('os'), path = require('path');
const { execFileSync } = require('child_process');
const quote = (s) => "'" + s.replace(/'/g, "'\\''") + "'";

/* webOS's file for the service: none (another webOS keeps it elsewhere), as it is after an install, and elevated.
 * And a TV without script(1): luna-send is run as it is. */
for (const { ready, unit, bare } of [{ ready: true, bare: true }, { ready: true }, { ready: false }, { ready: true, unit: 'jailed' }, { ready: true, unit: 'elevated' }]) {
  test('boot readiness uses a terminal and only starts Home+ after a successful ping: ' + ready + (unit ? ', ' + unit : '') + (bare ? ', no script(1)' : ''),
    { skip: process.platform !== 'linux' }, () => {
      const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus boot-'));
      try {
        const bin = path.join(dir, 'bin'), svc = path.join(dir, 'service'), calls = path.join(dir, 'calls');
        const elevate = path.join(dir, unit ? 'elevate-service' : 'absent'), file = path.join(dir, 'unit');
        const program = path.join(svc, 'homeplus-service');
        if (unit) {
          fs.writeFileSync(elevate, '#!/bin/sh\nprintf "elevate %s\\n" "$*" >> "$CALLS"\n', { mode: 0o755 });
          fs.writeFileSync(file, '[D-BUS Service]\nName=com.github.pbalazaar.homeplus.service\nExec=' +
            (unit === 'jailed' ? '/usr/bin/jailer -t native_devmode -i com.github.pbalazaar.homeplus.service -p ' + svc + '/ ' : '') +
            program + '\n');
        }
        fs.mkdirSync(bin); fs.mkdirSync(svc);
        fs.writeFileSync(path.join(svc, 'homeplus-service'), '', { mode: 0o755 });
        fs.writeFileSync(path.join(bin, 'sleep'), '#!/bin/sh\nexit 0\n', { mode: 0o755 });
        fs.writeFileSync(path.join(bin, 'luna-send'), '#!/bin/sh\n' +
          'printf "%s\\n" "$*" >> "$CALLS"\n' +
          (bare ? '' : '[ -t 1 ] || exit 0\n') +
          'printf "%s\\n" "$REPLY"\n', { mode: 0o755 });
        if (bare) { /* all it runs, but for script(1) */
          for (const name of ['cat', 'cut', 'date', 'grep', 'mkdir', 'mv', 'sed', 'tr']) {
            fs.symlinkSync(execFileSync('/bin/sh', ['-c', 'command -v ' + name], { encoding: 'utf8' }).trim(), path.join(bin, name));
          }
        }
        const script = path.join(dir, 'boot.sh'), log = path.join(dir, 'boot.log'), history = path.join(dir, 'boots.log');
        const ran = path.join(dir, 'ran');
        const source = fs.readFileSync(path.join(__dirname, '../init.d/50-homeplus'), 'utf8')
          .replace(/^SVC_DIR=.*$/m, () => 'SVC_DIR=' + quote(svc))
          .replace(/^ELEVATE=.*$/m, () => 'ELEVATE=' + quote(elevate))
          .replace(/^UNIT=.*$/m, () => 'UNIT=' + quote(file))
          .replace(/^LOG=.*$/m, () => 'LOG=' + quote(log))
          .replace(/^HISTORY=.*$/m, () => 'HISTORY=' + quote(history))
          .replace(/^RAN=.*$/m, () => 'RAN=' + quote(ran));
        fs.writeFileSync(script, source);
        fs.writeFileSync(log, 'the boot before\n');
        fs.writeFileSync(history, '2026-11-27T08:39:46Z boot 0badc0de up 51s: boot script started\n');
        execFileSync('/bin/sh', ['-c', '. "$1"; wait', 'homeplus-boot', script], {
          env: Object.assign({}, process.env, {
            PATH: bare ? bin : bin + path.delimiter + process.env.PATH, CALLS: calls, REPLY: JSON.stringify({ returnValue: ready })
          }), timeout: 10000
        });
        const lines = fs.readFileSync(calls, 'utf8').trim().split('\n');
        assert.equal(lines.filter((l) => l.includes('/startup ')).length, ready ? 1 : 0);
        assert.equal(lines.filter((l) => l.includes('/ping ')).length, ready ? 1 : 30);
        /* elevated first where webOS would start it in its jail; else Home+ comes first, and the look at it after */
        const order = lines.map((l) => (/^elevate com\.github\.pbalazaar\.homeplus\.service$/.test(l) ? 'elevate' : (/\/(ping|startup) /.exec(l) || [])[1]));
        if (unit) assert.deepEqual(order, unit === 'jailed' ? ['elevate', 'ping', 'startup'] : ['ping', 'startup', 'elevate']);
        assert.equal(fs.readFileSync(log + '.1', 'utf8'), 'the boot before\n', 'the last boot\'s log is kept');
        assert.ok(fs.statSync(ran).isDirectory(), 'the service can tell that it ran in this start-up');
        /* the start-ups' history, as the service writes it (boot_history.c): the boot id, and the uptime */
        const boot = fs.readFileSync('/proc/sys/kernel/random/boot_id', 'utf8').slice(0, 8);
        const said = fs.readFileSync(history, 'utf8').trim().split('\n');
        assert.equal(said.length, 3, said.join('\n'));
        assert.match(said[0], / boot 0badc0de /, 'the history is added to');
        assert.match(said[1], new RegExp(`^\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\dZ boot ${boot} up \\d+s: boot script started$`));
        assert.match(said[2], ready ? / boot script done: the service is up; startup: \{"returnValue":true\}$/
          : / boot script done: the service didn't answer for a minute$/);
      } finally { fs.rmSync(dir, { recursive: true, force: true }); }
    });
}
