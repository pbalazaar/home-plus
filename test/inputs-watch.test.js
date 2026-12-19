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
