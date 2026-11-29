/* The start-ups' history (service/boot-history.js): what each start-up of the TV did, kept across restarts,
 * and a start-up Homebrew Channel skipped init.d in (its failsafe mode) told apart from one it didn't. */
'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const remove = require('../service/remove');
const createHistory = require('../service/boot-history');

const BOOT = '3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10';

/* a TV's /proc as the module reads it (boot: its boot_id, up: seconds since it started), a history in it,
 * and setTimeout taken: timers[] gets each [fn, ms] */
function tv({ boot = BOOT, up = 54.3, before = '', keep, scriptFile, now } = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus boots-'));
  const file = path.join(dir, 'homeplus-boots.log'), bootIdFile = path.join(dir, 'boot_id'), uptimeFile = path.join(dir, 'uptime');
  if (boot !== null) fs.writeFileSync(bootIdFile, boot + '\n');
  if (up !== null) fs.writeFileSync(uptimeFile, `${up} 120.50\n`);
  if (before) fs.writeFileSync(file, before);
  const logged = [], timers = [], writes = [];
  const history = createHistory({
    file, bootIdFile, uptimeFile, keep, scriptFile, now, log: (...parts) => logged.push(parts.join(' ')),
    write: (f, text) => { writes.push(f); fs.writeFileSync(f, text); },
    setTimeout: (fn, ms) => { timers.push([fn, ms]); return { unref() {} }; }
  });
  const lines = () => fs.readFileSync(file, 'utf8').trim().split('\n');
  return { dir, file, history, logged, timers, writes, lines, done: () => remove.rmSync(dir, { recursive: true, force: true }) };
}

const SCRIPT = (boot, up) => `2026-11-28T14:04:30Z boot ${boot} up ${up}s: boot script started\n`;

test('start-up history: a line has the time, this start-up\'s boot id and how long the TV has been up', () => {
  const t = tv();
  try {
    t.history.note('something');
    assert.match(t.lines()[0], /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ boot 3f2a9c1e up 54s: something$/);
  } finally { t.done(); }
});

test('start-up history: the service, started by the boot script, says it started', () => {
  const t = tv({ before: SCRIPT('0badc0de', 50) + SCRIPT('3f2a9c1e', 51) });
  try {
    t.history.start('0.26.0');
    assert.match(t.lines()[2], / boot 3f2a9c1e up 54s: service 0\.26\.0 started$/);
    assert.equal(t.lines().length, 3);
    assert.deepEqual(t.timers, [], 'nothing to check later');
    assert.equal(t.history.bootScriptRan(), true);
  } finally { t.done(); }
});

test('start-up history: a start-up the boot script didn\'t run in (Homebrew Channel\'s failsafe mode) says so', () => {
  const t = tv({ up: 4000.2, before: SCRIPT('0badc0de', 51) }); /* (the one before's line, not this one's) */
  try {
    t.history.start('0.26.0');
    const lines = t.lines();
    assert.match(lines[1], / up 4000s: service 0\.26\.0 started with no boot script in this start-up yet$/);
    assert.match(lines[2], / up 4000s: Home\+'s boot script didn't run in this start-up: Homebrew Channel skips its init\.d after a start-up that didn't finish \(its failsafe mode\)$/);
    assert.match(t.logged.join('\n'), /failsafe mode/, 'in the service\'s log too');
    assert.deepEqual(t.timers, []);
  } finally { t.done(); }
});

for (const late of [true, false]) {
  test(`start-up history: started early, the service looks again once the boot script would have run (it ${late ? 'did, late' : 'didn\'t'})`, () => {
    const t = tv({ up: 30.9, before: SCRIPT('0badc0de', 50) });
    try {
      t.history.start('0.26.0');
      assert.equal(t.timers.length, 1);
      assert.equal(t.timers[0][1], 150 * 1000, 'three minutes into the start-up');
      if (late) fs.appendFileSync(t.file, SCRIPT('3f2a9c1e', 95));
      t.timers[0][0]();
      const lines = t.lines();
      assert.match(lines[1], / service 0\.26\.0 started with no boot script in this start-up yet$/);
      assert.equal(lines.length, 3);
      if (late) assert.match(lines[2], /3f2a9c1e up 95s: boot script started$/, 'no failsafe line');
      else assert.match(lines[2], /didn't run in this start-up/);
    } finally { t.done(); }
  });
}

test('start-up history: no line of the boot script\'s in it yet (a Home+ from before it, or none installed till now): it can\'t tell', () => {
  const t = tv({ up: 4000.2 });
  try {
    t.history.start('0.26.0');
    assert.match(t.lines()[0], / up 4000s: service 0\.26\.0 started$/);
    assert.equal(t.lines().length, 1, 'no failsafe line');
    assert.deepEqual(t.timers, []);
    assert.equal(t.history.bootScriptRan(), null);
    assert.deepEqual(t.logged, []);
  } finally { t.done(); }
});

test('start-up history: Home+ installed or updated in this start-up: the boot script that ran at its start was another\'s', () => {
  const t = tv({ up: 4000.2, before: SCRIPT('0badc0de', 51) });
  const scriptFile = path.join(t.dir, '50-homeplus');
  fs.writeFileSync(scriptFile, '#!/bin/sh\n'); /* (written just now: 4000 s into this start-up) */
  const at = fs.statSync(scriptFile).ctimeMs;
  try {
    const updated = createHistory({ file: t.file, bootIdFile: path.join(t.dir, 'boot_id'), uptimeFile: path.join(t.dir, 'uptime'), scriptFile,
      now: () => at + 1000, log: (...parts) => t.logged.push(parts.join(' ')), write: () => {}, setTimeout: () => ({ unref() {} }) });
    updated.start('0.26.0');
    assert.match(t.lines()[1], / service 0\.26\.0 started$/);
    assert.equal(t.lines().length, 2, 'no failsafe line');
    assert.equal(updated.bootScriptRan(), null);
    /* the same file from before the start-up began: it's this script that didn't run */
    const before = createHistory({ file: t.file, bootIdFile: path.join(t.dir, 'boot_id'), uptimeFile: path.join(t.dir, 'uptime'), scriptFile,
      now: () => at + 4001 * 1000, log: () => {}, write: () => {}, setTimeout: () => ({ unref() {} }) });
    assert.equal(before.bootScriptRan(), false);
  } finally { t.done(); }
});

test('start-up history: away from a TV (no /proc), the service only says it started', () => {
  const t = tv({ boot: null, up: null });
  try {
    t.history.start('0.26.0');
    assert.match(t.lines()[0], / boot \? up \?s: service 0\.26\.0 started$/);
    assert.equal(t.lines().length, 1);
    assert.deepEqual(t.timers, []);
  } finally { t.done(); }
});

test('start-up history: kept to its last lines, trimmed now and then (whole or not at all)', () => {
  const old = Array.from({ length: 12 }, (_, i) => `2026-11-01T00:00:${String(i).padStart(2, '0')}Z boot 0badc0de up 9s: old ${i}`);
  const t = tv({ keep: 10, before: old.join('\n') + '\n' });
  try {
    t.history.note('new'); /* 13 lines: more than 10 + 10/4 */
    assert.deepEqual(t.writes, [t.file]);
    const lines = t.lines();
    assert.equal(lines.length, 10);
    assert.match(lines[0], /: old 3$/);
    assert.match(lines[9], /: new$/);
    t.history.note('newer'); /* 11: not yet */
    assert.equal(t.writes.length, 1);
    assert.equal(t.lines().length, 11);
  } finally { t.done(); }
});

test('start-up history: a history it can\'t write goes to the service\'s log, and nothing breaks', () => {
  const t = tv();
  try {
    fs.mkdirSync(t.file); /* (a folder where the file should be) */
    t.history.note('something');
    assert.match(t.logged.join('\n'), /^start-up history: /);
  } finally { t.done(); }
});
