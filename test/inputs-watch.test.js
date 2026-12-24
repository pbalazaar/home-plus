/* The inputs' row follows a device turned on or off while Home+ is up: eim tells its subscribers, and with the row
 * on the service sends the launcher the event "apps", on which it asks for its apps again. The real service.js on
 * the preview harness's stand-in webOS. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { startService, until } = require('./helpers');

const hdmi = (n, more) => Object.assign({ id: `HDMI_${n}`, appId: `com.webos.app.hdmi${n}`, label: `HDMI ${n}`, hdmiPlugIn: true }, more);
const says = (...devices) => ({ returnValue: true, devices });

async function start(t, row, script) {
  const home = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-inputs-'));
  fs.writeFileSync(path.join(home, 'apps.txt'), 'netflix|Netflix');
  const svc = await startService(home, { HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({ getAllInputStatus: script }) });
  t.after(() => svc.stop());
  if (row) await svc.call('POST', '/api/prefs', { body: { inputsRow: true } });
  return Object.assign(svc, { log: () => fs.readFileSync(path.join(home, 'service.log'), 'utf8') });
}

test('inputs watch: grid alone follows a port being plugged in', async (t) => {
  const svc = await start(t, false, [[0, says(hdmi(1, { hdmiPlugIn: false }))], [1500, says(hdmi(1))]]);
  await svc.call('POST', '/api/prefs', { body: { inputsGrid: true } });
  await until(() => svc.log().includes(' inputs changed\n'), 5000, 'grid refresh');
});

async function heard(svc, ms) { /* the events the launcher hears in that while */
  const events = [];
  for (const till = Date.now() + ms; Date.now() < till;) events.push(...(await svc.call('GET', '/api/events')).json.events);
  return events;
}

test('inputs watch: a device turned on, renamed or off, with the row on, has the launcher ask for its apps again', async (t) => {
  const svc = await start(t, true, [
    [0, says(hdmi(1), hdmi(2, { hdmiPlugIn: false }))], /* how things are: nothing to say */
    [1500, says(hdmi(1), hdmi(2))], /* a console turned on */
    [2500, says(hdmi(1), hdmi(2, { spdProductDescription: 'PS5' }))], /* CEC names it */
    [3500, says(hdmi(1), hdmi(2, { spdProductDescription: 'PS5' }))], /* the same again */
    [4500, says(hdmi(1))] /* and off */
  ]);
  await until(() => svc.log().split(' inputs changed\n').length === 4, 10000, 'the three changes');
  assert.equal(svc.log().split(' inputs changed\n').length, 4, 'three changes, and the same list again is none');
});

test('inputs watch: the event reaches the launcher, and not with the row off', async (t) => {
  const on = await start(t, true, [[0, says(hdmi(1))], [1500, says(hdmi(1), hdmi(2))]]);
  assert.ok((await heard(on, 5000)).includes('apps'), 'the row on: the launcher hears "apps"');
  const off = await start(t, false, [[0, says(hdmi(1))], [1500, says(hdmi(1), hdmi(2))]]);
  assert.ok(!(await heard(off, 4000)).includes('apps'), 'the row off: nothing to follow');
  assert.ok(!off.log().includes(' inputs changed\n'));
});

test('inputs watch: a player behind an AV receiver turned on changes the row', async (t) => {
  const port = (sub) => ({ id: 'HDMI_2', label: 'SR6010', appId: 'com.webos.app.hdmi2', hdmiPlugIn: true, spdProductDescription: 'SR6010',
    lastUniqueId: 11, subList: [{ id: 'SIMPLINK', uniqueId: 11, depth: 2, osdName: 'Z9X 8K', cecPower: sub }] });
  const svc = await start(t, true, [[0, says(port('Off'))], [1500, says(port('On'))]]);
  await until(() => svc.log().includes(' inputs changed\n'), 10000, 'the player on');
});

test('inputs: with eim silent, the apps don\'t wait for it (the row on)', async (t) => {
  const home = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-inputs-silent-'));
  fs.writeFileSync(path.join(home, 'apps.txt'), 'netflix|Netflix');
  const svc = await startService(home, { HOMEPLUS_PREVIEW_LUNA_SILENT: 'getAllInputStatus', HOMEPLUS_LUNA_TIMEOUT_MS: '15000' });
  t.after(() => svc.stop());
  await svc.call('POST', '/api/prefs', { body: { inputsRow: true } });
  const at = Date.now(), r = await svc.call('GET', '/api/apps');
  assert.equal(r.status, 200);
  assert.ok(Date.now() - at < 5000, `answered in ${Date.now() - at} ms, not after luna's 15 s`);
  assert.deepEqual(r.json.apps.map((a) => a.id), ['netflix'], 'the apps, without the inputs for now');
});

/* the launcher asks for its apps again on each "apps": count the asks over a while */
async function asks(svc, ms) {
  let n = 1, last = await svc.call('GET', '/api/apps');
  for (const till = Date.now() + ms; Date.now() < till;) {
    const events = (await svc.call('GET', '/api/events')).json.events;
    if (events.includes('apps')) { n++; last = await svc.call('GET', '/api/apps'); }
  }
  return { n, last };
}

async function slowEim(t, env) {
  const home = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-inputs-slow-'));
  fs.writeFileSync(path.join(home, 'apps.txt'), 'netflix|Netflix');
  const svc = await startService(home, Object.assign({ HOMEPLUS_PREVIEW_LUNA_LOG: path.join(home, 'luna.log') }, env));
  t.after(() => svc.stop());
  await svc.call('POST', '/api/prefs', { body: { inputsRow: true } });
  while (!(await svc.call('GET', '/api/events')).json.events.includes('apps')); /* (turning the row on says it once itself) */
  return Object.assign(svc, {
    eim: () => fs.readFileSync(path.join(home, 'luna.log'), 'utf8').split('\n').filter((l) => l.includes('getAllInputStatus') && !l.includes('"subscribe":true')).length
  });
}

test('inputs: eim that times out never has the launcher ask again (no loop)', async (t) => {
  const svc = await slowEim(t, { HOMEPLUS_PREVIEW_LUNA_SILENT: 'getAllInputStatus$', HOMEPLUS_LUNA_TIMEOUT_MS: '3000' });
  const { n } = await asks(svc, 12000);
  assert.equal(n, 1, 'a timeout is no answer: no "apps", so one ask');
});

test('inputs: eim that answers late is kept for the next ask, which doesn\'t ask eim again (no loop)', async (t) => {
  const svc = await slowEim(t, { HOMEPLUS_PREVIEW_LUNA_SLOW: 'getAllInputStatus$=3000' });
  const { n, last } = await asks(svc, 12000);
  assert.equal(n, 2, 'the late answer: one "apps", then no more');
  assert.equal(svc.eim(), 1, 'eim asked once');
  assert.ok(last.json.apps.some((a) => a.input), 'the second answer has the inputs, from the kept answer');
});

test('inputs: a change while eim is still answering makes that answer old', async (t) => {
  const home = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-inputs-old-'));
  const before = says(hdmi(1)), after = says(hdmi(1), hdmi(2)), tv = (v) => fs.writeFileSync(path.join(home, 'inputs.json'), JSON.stringify(v));
  fs.writeFileSync(path.join(home, 'apps.txt'), 'netflix|Netflix');
  tv(before);
  const log = path.join(home, 'luna.log');
  const svc = await startService(home, { HOMEPLUS_PREVIEW_LUNA_LOG: log, HOMEPLUS_PREVIEW_LUNA_SLOW: 'getAllInputStatus$=6000',
    HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify({ getAllInputStatus: [[0, before], [5000, after]] }) });
  t.after(() => svc.stop());
  const calls = () => fs.readFileSync(log, 'utf8').split('\n').filter((l) => l.includes('getAllInputStatus') && l.includes('"params"'));
  await svc.call('POST', '/api/prefs', { body: { inputsRow: true } });
  while (!(await svc.call('GET', '/api/events')).json.events.includes('apps')); /* (turning the row on) */
  const first = svc.call('GET', '/api/apps');
  await until(() => calls().length === 1, 5000, 'eim asked');
  tv(after); /* plugged in once eim has read its inputs: its answer, 6 s later, is of before */
  await first;
  const { last } = await asks(svc, 16000);
  assert.deepEqual(last.json.apps.filter((a) => a.input).map((a) => a.id), ['com.webos.app.livetv', 'com.webos.app.hdmi1', 'com.webos.app.hdmi2'], 'the row has what was plugged in');
  assert.equal(calls().length, 2, 'eim asked anew for the change, and no more');
});

test('inputs: eim refusing keeps Live TV in the row, and has the launcher ask no more', async (t) => {
  const home = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-inputs-refused-'));
  fs.writeFileSync(path.join(home, 'apps.txt'), 'netflix|Netflix');
  const svc = await startService(home, { HOMEPLUS_PREVIEW_LUNA_REFUSED: 'getAllInputStatus$' });
  t.after(() => svc.stop());
  await svc.call('POST', '/api/prefs', { body: { inputsRow: true } });
  while (!(await svc.call('GET', '/api/events')).json.events.includes('apps')); /* (turning the row on) */
  const { n, last } = await asks(svc, 4000);
  assert.deepEqual(last.json.apps.map((a) => [a.id, !!a.input]), [['com.webos.app.livetv', true], ['netflix', false]]);
  assert.equal(n, 1);
});

test('inputs: a port with a device behind it keeps LG\'s name for it', async (t) => {
  /* an LG C3's HDMI 2: a soundbar with a PlayStation 5 behind it, whose name the port's signal has while it's on */
  const home = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-inputs-names-'));
  fs.writeFileSync(path.join(home, 'apps.txt'), 'netflix|Netflix');
  fs.writeFileSync(path.join(home, 'inputs.json'), JSON.stringify(says(
    hdmi(1, { spdProductDescription: 'Xbox' }), /* (nothing behind it: named for what's plugged in) */
    hdmi(2, { label: 'HW-Q990F', spdProductDescription: 'PS5', lastUniqueId: 4,
      subList: [{ id: 'SIMPLINK', uniqueId: 4, depth: 2, osdName: 'PlayStation 5', physicalAddress: 8448 }] }))));
  const svc = await startService(home, {});
  t.after(() => svc.stop());
  await svc.call('POST', '/api/prefs', { body: { inputsRow: true } });
  const r = await svc.call('GET', '/api/apps');
  assert.deepEqual(r.json.apps.filter((a) => a.input).map((a) => a.title), ['Live TV', 'Xbox', 'HW-Q990F', 'PlayStation 5']);
});
