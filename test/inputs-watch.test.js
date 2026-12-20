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

test('inputs: the device in use behind a port is named, one behind an AV receiver too (an LG G4 on webOS 10.3.1)', () => {
  const { inputDevice } = require('../service/control');
  /* HDMI 2 as that TV said it: a Marantz receiver, and a player behind it in use (lastUniqueId 11) */
  const receiver = { id: 'HDMI_2', label: 'SR6010', appId: 'com.webos.app.hdmi2', hdmiPlugIn: true, spdProductDescription: 'SR6010',
    lastUniqueId: 11, subList: [
      { id: 'SIMPLINK', uniqueId: 3, depth: 1, osdName: 'AV Receiver', cecPower: 'On' },
      { id: 'SIMPLINK', uniqueId: 5, depth: 1, osdName: 'SR6010', cecPower: 'On' },
      { id: 'SIMPLINK', uniqueId: 11, depth: 2, osdName: 'Z9X 8K', cecPower: 'On' }] };
  assert.equal(inputDevice(receiver), 'Z9X 8K', 'the player behind the receiver, as LG\'s list of inputs names it');
  const off = Object.assign({}, receiver, { subList: receiver.subList.map((s) => s.uniqueId === 11 ? Object.assign({}, s, { cecPower: 'Off' }) : s) });
  assert.equal(inputDevice(off), 'SR6010', 'turned off: the port\'s own name again');
  assert.equal(inputDevice({ label: 'PS5', lastUniqueId: -1, hdmiPlugIn: true,
    subList: [{ id: 'URCU', brandName: 'PS5' }] }), '', 'nothing in use and no name of its own: none');
});

test('inputs: a device turned on behind another on a port is a capsule of its own (the G4\'s Z9X 8K behind its receiver)', () => {
  const { inputsBehind } = require('../service/control');
  const subs = (power) => [
    { id: 'SIMPLINK', uniqueId: 3, depth: 1, osdName: 'AV Receiver', cecPower: 'On' },
    { id: 'SIMPLINK', uniqueId: 5, depth: 1, osdName: 'SR6010', cecPower: 'On' },
    { id: 'SIMPLINK', uniqueId: 11, depth: 2, osdName: 'Z9X 8K', cecPower: power, physicalAddress: 8960 },
    { id: 'URCU', brandName: 'Z9X' }];
  assert.deepEqual(inputsBehind({ subList: subs('On') }), [{ uniqueId: 11, name: 'Z9X 8K', address: '2300' }], 'the player, not the receiver itself');
  assert.deepEqual(inputsBehind({ subList: subs('Off') }), [], 'turned off: no capsule');
  assert.deepEqual(inputsBehind({}), []);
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
