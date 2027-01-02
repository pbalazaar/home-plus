/* Getting back to Home+: an app that quits brings Home+ at once (SAM would bring LG's home a second later, which
 * Home+ then replaced), and SAM bringing Home+ back tells the launcher, which only checks every 100 ms while
 * hidden. The service runs on the preview's stand-in webOS, whose subscriptions say what each test scripts. */
'use strict';

const { describe, test } = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const http = require('http');
const os = require('os');
const path = require('path');
const { startService, sleep, until, jsonLines } = require('./helpers');

const HP = 'com.github.pbalazaar.homeplus';
/* Netflix in front, then no app, as on the C3 when an app quits: SAM says it closed, then that nothing's in front */
const IN_FRONT = [[1500, { appId: 'netflix' }], [2000, { appId: '' }]];
const CLOSED = [[1930, { event: 'close', appId: 'netflix' }], [1940, { event: 'stop', appId: 'netflix' }]];

/* the service, with subscriptions saying subs ({"<method>": [[ms, payload], ...]}, from when it subscribed; its watches
 * at start-up all count from when it has made them, so one script's times can be read against another's) */
async function start(subs, env = {}, config) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-return-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix,youtube|YouTube,com.webos.app.livetv|Live TV');
  if (config) {
    fs.mkdirSync(path.join(dir, 'config'));
    fs.writeFileSync(path.join(dir, 'config', 'config.json'), JSON.stringify(config));
    env = Object.assign({}, env, { HOMEPLUS_PREVIEW_KEEP_CONFIG: '1' });
  }
  const luna = path.join(dir, 'luna.log');
  const svc = await startService(dir, Object.assign({
    HOMEPLUS_PREVIEW_LUNA_LOG: luna,
    HOMEPLUS_PREVIEW_SUBSCRIPTIONS: JSON.stringify(subs),
    HOMEPLUS_LOG: path.join(dir, 'service.log'),
    HOMEPLUS_RECENTS_FILE: path.join(dir, 'recents.json')
  }, env));
  const lines = () => jsonLines(luna);
  return {
    svc,
    lines,
    launches: () => lines().filter((l) => l.uri === 'luna://com.webos.applicationManager/launch' && l.params && l.params.id === HP),
    said: (uri, appId) => lines().find((l) => l.uri.endsWith(uri) && l.said && l.said.appId === appId),
    log: () => fs.readFileSync(path.join(dir, 'service.log'), 'utf8'),
    async stop() {
      await svc.stop();
      fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
    }
  };
}

/* the launcher's open request for the service's events: resolves with them, or null after ms */
function events(svc, ms) {
  return new Promise((resolve) => {
    const req = http.get({ host: '127.0.0.1', port: svc.port, path: '/api/events', headers: { 'X-Homeplus-Token': svc.token } }, (res) => {
      let b = '';
      res.on('data', (c) => { b += c; });
      res.on('end', () => resolve(JSON.parse(b).events));
    });
    req.on('error', () => resolve(null));
    setTimeout(() => { req.destroy(); resolve(null); }, ms);
  });
}

describe('getting back to Home+', { concurrency: Math.min(4, Math.max(2, os.cpus().length)) }, () => {
  test('an app that quits: Home+ is launched at once, not after LG home', async () => {
    const t = await start({ getForegroundAppInfo: IN_FRONT, getAppLifeEvents: CLOSED });
    try {
      await until(() => t.launches().length, 4000, 'Home+ launched');
      const ms = t.launches()[0].t - t.said('getForegroundAppInfo', '').t;
      /* (45: the service's 50 ms can read a millisecond or two short here: it doesn't time them on Date.now()'s
       * clock; CI saw 49) */
      assert.ok(ms >= 45 && ms < 300, `launched ${ms} ms after the app quit (50 ms for another app to say it's coming)`);
      /* (the service logs the takeover once SAM has answered, a moment after the launch) */
      await until(() => /home takeover \(netflix quit\) ->/.test(t.log()), 2000, 'the takeover in the service log');
      assert.match(t.log(), /home takeover \(netflix quit\) -> com\.github\.pbalazaar\.homeplus ok/);
    } finally {
      await t.stop();
    }
  });

  test('an app that quits, SAM saying so after the screen empties: Home+ is launched then', async () => {
    const t = await start({ getForegroundAppInfo: IN_FRONT, getAppLifeEvents: [[2300, { event: 'stop', appId: 'netflix' }]] });
    try {
      await until(() => t.launches().length, 4000, 'Home+ launched');
      const ms = t.launches()[0].t - t.said('getAppLifeEvents', 'netflix').t;
      assert.ok(ms >= 45 && ms < 300, `launched ${ms} ms after SAM said the app closed`); /* (45: as above) */
    } finally {
      await t.stop();
    }
  });

  test('an app sent to the background (LG brings back the app before it): left to LG', async () => {
    const t = await start({ getForegroundAppInfo: IN_FRONT, getAppLifeEvents: [[1950, { event: 'background', appId: 'netflix' }]] });
    try {
      await until(() => t.said('getForegroundAppInfo', ''), 4000, 'no app in front');
      await sleep(500);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('Home+ itself going (closed, or being removed): not launched again', async () => {
    const t = await start({ getForegroundAppInfo: [[1500, { appId: HP }], [2000, { appId: '' }]],
      getAppLifeEvents: [[1940, { event: 'stop', appId: HP }]] });
    try {
      await until(() => t.said('getForegroundAppInfo', ''), 4000, 'no app in front');
      await sleep(500);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('another app on its way to the front: left to it', async () => {
    /* (LG's compositor brings back the app before one that sets _WEBOS_LAUNCH_PREV_APP_AFTER_CLOSING) */
    const t = await start({ getForegroundAppInfo: IN_FRONT, getAppLifeEvents: [...CLOSED, [2020, { event: 'launch', appId: 'youtube' }]] });
    try {
      await until(() => t.said('getForegroundAppInfo', ''), 4000, 'no app in front');
      await sleep(500);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('the TV turning off: not launched', async () => {
    const t = await start({ getForegroundAppInfo: IN_FRONT, getAppLifeEvents: CLOSED,
      getPowerState: [[1000, { state: 'Active', processing: 'Request Power Off' }]] });
    try {
      await until(() => t.said('getForegroundAppInfo', ''), 4000, 'no app in front');
      await sleep(500);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('waking from standby opens Home+ when Live TV appears', async () => {
    const t = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      await until(() => t.launches().length, 2000, 'Home+ after wake');
      const live = t.said('getForegroundAppInfo', 'com.webos.app.livetv');
      assert.ok(t.launches()[0].t - live.t < 1500, 'Home+ launched after Live TV remained in front');
      await sleep(800);
      assert.equal(t.launches().length, 1);
      assert.match(t.log(), /power wake Active Standby -> Active/);
    } finally {
      await t.stop();
    }
  });

  // Already configured through Default Home App and Open Home+ at Startup.
  const systemStartup = { homeAsked: true, homeMode: 'watch', homeOverride: true,
    defaultHomeEnabled: true, startupEnabled: true };
  for (const appId of ['', 'com.webos.app.livetv', 'com.webos.app.hdmi1']) {
    for (const at of [450, 650]) {
      test(`normal power wake goes straight to Home+ from ${appId || 'blank'} (${at})`, async () => {
        const tv = await start({
          getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
          getForegroundAppInfo: [[120, { appId: HP }], [at, { appId }]]
        }, { HOMEPLUS_PREVIEW_POWER_REASON: 'remoteKey', HOMEPLUS_PREVIEW_POWER_REASON_DELAY: '200' }, systemStartup);
        try {
          await until(() => tv.launches().length, 2500, 'direct Home+ after power wake');
          assert.equal(tv.launches().length, 1);
          assert.equal(tv.lines().filter((l) => l.uri.endsWith('/launch') && l.params.id === 'com.webos.app.home').length, 0);
        } finally { await tv.stop(); }
      });
    }
  }
  for (const reason of ['wakeOnWiFi', 'hdmiCec', 'unknown']) {
    test(`an input wake is preserved for ${reason}`, async () => {
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: [[120, { appId: 'com.webos.app.hdmi1' }], [600, { appId: 'com.webos.app.hdmi1' }]]
      }, { HOMEPLUS_PREVIEW_POWER_REASON: reason }, systemStartup);
      try {
        await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.hdmi1'), 2000, 'input foreground');
        await sleep(1500);
        assert.equal(tv.launches().length, 0);
      } finally { await tv.stop(); }
    });
  }
  for (const [name, later, route, body] of [
    ['an app', [[800, { appId: 'netflix' }]]],
    ['a different HDMI input', [[800, { appId: 'com.webos.app.hdmi2' }]]],
    ['an explicit launch', [], '/api/launch', { id: 'netflix' }],
    ['an explicit input', [], '/api/control', { action: 'input', value: 'com.webos.app.hdmi1' }],
    ['Startup Off', [], '/api/home', { startupEnabled: false }]
  ]) {
    test(`a slow power-reason reply cannot override ${name}`, async () => {
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: [[120, { appId: 'com.webos.app.hdmi1' }], [600, { appId: 'com.webos.app.hdmi1' }], ...later]
      }, { HOMEPLUS_PREVIEW_POWER_REASON: 'remoteKey', HOMEPLUS_PREVIEW_POWER_REASON_DELAY: '500' }, systemStartup);
      try {
        await until(() => tv.lines().some((l) => l.uri.endsWith('/getPowerOnReason')), 2000, 'reason lookup');
        if (route) assert.equal((await tv.svc.call('POST', route, { body })).status, 200);
        await sleep(1600);
        assert.equal(tv.launches().length, 0);
      } finally { await tv.stop(); }
    });
  }
  for (const config of [undefined, systemStartup]) {
    test(`a delayed wake foreground does not mistake old Home+ for a completed return (${config ? 'system' : 'watch'})`, async () => {
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: [[120, { appId: HP }], [1000, { appId: 'com.webos.app.livetv' }]]
      }, {}, config);
      try {
        await until(() => tv.launches().length, 3500, 'Home+ after delayed wake foreground');
        assert.equal(tv.launches().length, 1);
      } finally { await tv.stop(); }
    });
  }
  for (const apps of [['com.webos.app.livetv', 'com.webos.app.home'], ['com.webos.app.home', 'com.webos.app.livetv']]) {
    test(`a wake fallback changing from ${apps[0]} to ${apps[1]} reschedules its return`, async () => {
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: apps[0] }], [850, { appId: apps[1] }]]
      }, {}, systemStartup);
      try {
        await until(() => tv.launches().length, 3500, 'Home+ after the wake fallback changes');
        assert.equal(tv.launches().length, 1);
      } finally { await tv.stop(); }
    });
  }
  for (const at of [450, 650]) {
    test(`system Home at startup replaces LG Home arriving ${at < 500 ? 'before' : 'after'} the wake event`, async () => {
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: [[120, { appId: HP }], [210, { appId: '' }], [at, { appId: 'com.webos.app.home' }]]
      }, {}, systemStartup);
      try {
        await until(() => tv.launches().length, 3500, 'system Home+ after wake into LG Home');
        assert.equal(tv.launches().length, 1);
      } finally { await tv.stop(); }
    });
  }
  for (const [name, config, foreground] of [
    ['Startup Off leaves LG Home', Object.assign({}, systemStartup, { startupEnabled: false }), [[600, { appId: 'com.webos.app.home' }]]],
    ['Home Button Off leaves LG Home', Object.assign({}, systemStartup, { defaultHomeEnabled: false, homeOverride: false }), [[600, { appId: 'com.webos.app.home' }]]],
    ['HDMI wake stays on HDMI', systemStartup, [[600, { appId: 'com.webos.app.hdmi1' }]]],
    ['HDMI after the wake launcher cancels its return', systemStartup, [[600, { appId: 'com.webos.app.home' }], [850, { appId: 'com.webos.app.hdmi2' }]]],
    ['a resumed app stays in front', systemStartup, [[600, { appId: 'netflix' }]]],
    ['Live TV without Home+ before standby stays in front', systemStartup, [[120, { appId: 'netflix' }], [600, { appId: 'com.webos.app.livetv' }]]],
    ['LG Home opened outside the wake window stays open', systemStartup, [[5800, { appId: 'com.webos.app.home' }]]]
  ]) {
    test(`system startup: ${name}`, async () => {
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: foreground
      }, {}, config);
      try {
        await until(() => tv.said('getForegroundAppInfo', foreground[foreground.length - 1][1].appId), 7000, name);
        await sleep(900);
        assert.equal(tv.launches().length, 0);
      } finally { await tv.stop(); }
    });
  }
  for (const [name, route, body] of [
    ['Startup turned Off', '/api/home', { startupEnabled: false }],
    ['LG Home selected explicitly', '/api/launch', { id: 'com.webos.app.home' }],
    ['an input selected explicitly', '/api/control', { action: 'input', value: 'com.webos.app.livetv' }]
  ]) {
    test(`system startup: ${name} cancels a queued return`, async () => {
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
        getForegroundAppInfo: [[600, { appId: 'com.webos.app.home' }]]
      }, {}, systemStartup);
      try {
        await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.home'), 2000, 'LG Home after wake');
        assert.equal((await tv.svc.call('POST', route, { body })).status, 200);
        await sleep(900);
        assert.equal(tv.launches().length, 0);
      } finally { await tv.stop(); }
    });
  }

  test('the foreground clearing just before standby still counts as Home+ in front', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [300, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [250, { appId: '' }], [600, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      await until(() => tv.launches().length, 2000, 'Home+ after foreground cleared for standby');
      assert.equal(tv.launches().length, 1);
    } finally {
      await tv.stop();
    }
  });

  test('Home close cleanup keeps the recent foreground needed at standby', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [200, { state: 'Active', processing: 'Request Power Off' }],
        [500, { state: 'Active Standby' }], [750, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [250, { appId: '' }], [850, { appId: 'com.webos.app.livetv' }]],
      getAppLifeEvents: [[230, { event: 'close', appId: HP }], [240, { event: 'stop', appId: HP }]]
    });
    try {
      await until(() => tv.launches().length, 2500, 'Home+ after close cleanup and standby');
      assert.equal(tv.launches().length, 1);
    } finally {
      await tv.stop();
    }
  });

  for (const [order, cleared, closed] of [['close first', 250, 230], ['foreground first', 230, 250]]) {
    test(`a manual Home close is not remembered at standby (${order})`, async () => {
      /* Standby arrives before the 50 ms quit grace finishes. Home+ itself needs no launch grace. */
      const tv = await start({
        getPowerState: [[100, { state: 'Active' }], [270, { state: 'Active Standby' }], [750, { state: 'Active' }]],
        getForegroundAppInfo: [[120, { appId: HP }], [cleared, { appId: '' }], [850, { appId: 'com.webos.app.livetv' }]],
        getAppLifeEvents: [[closed, { event: 'close', appId: HP }], [closed + 5, { event: 'stop', appId: HP }]]
      });
      try {
        await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.livetv'), 2000, 'Live TV after wake');
        await sleep(1100);
        assert.equal(tv.launches().length, 0);
      } finally {
        await tv.stop();
      }
    });
  }

  test('an old empty foreground does not count as Home+ before standby', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [2500, { state: 'Active Standby' }], [2750, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [250, { appId: '' }], [2850, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.livetv'), 3500, 'Live TV after wake');
      await sleep(1100);
      assert.equal(tv.launches().length, 0);
    } finally {
      await tv.stop();
    }
  });

  test('No Flash also restores Home+ after standby', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [700, { state: 'Active Standby' }], [950, { state: 'Active' }]],
      getForegroundAppInfo: [[500, { appId: HP }], [1050, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      assert.equal((await tv.svc.call('POST', '/api/home', { body: { mode: 'redirect' } })).json.mode, 'redirect');
      await until(() => tv.launches().length, 2500, 'Home+ after wake with No Flash');
      assert.equal(tv.launches().length, 1);
    } finally {
      await tv.stop();
    }
  });

  /* Home+'s service can start long after the TV (43 s on a CX, issue 163), with LG's home on screen already */
  for (const appId of ['com.webos.app.home', 'com.webos.app.fullhome']) {
    for (const homeMode of ['watch', 'redirect']) {
      test(`LG's home in front as the service starts is replaced by Home+ (${appId}, ${homeMode})`, async () => {
        const t = await start({ getForegroundAppInfo: [[5, { appId }]] }, { HOMEPLUS_PREVIEW_REDIRECT: '1' }, { homeMode, homeAsked: true });
        try {
          await until(() => t.launches().length, 4000, 'Home+ launched');
        } finally {
          await t.stop();
        }
      });
    }
  }

  /* No Flash's page is com.webos.app.home's, and webOS 4.5 and 5 have another LG home too */
  for (const [appId, launches] of [['com.webos.app.home', 0], ['com.webos.app.fullhome', 1]]) {
    test(`No Flash's page in place: ${appId} ${launches ? 'is replaced by Home+' : 'opens Home+ itself'}`, async () => {
      const t = await start({ getForegroundAppInfo: [[5, { appId: 'com.webos.app.hdmi1' }], [3500, { appId }]] },
        { HOMEPLUS_PREVIEW_REDIRECT: '1' }, { homeMode: 'redirect', homeAsked: true });
      try {
        await until(() => t.said('getForegroundAppInfo', appId), 6000, 'LG home in front');
        assert.match(t.log(), /no-flash mode on/, 'the page was in place before');
        await sleep(500);
        assert.equal(t.launches().length, launches);
      } finally {
        await t.stop();
      }
    });
  }

  test('HDMI in front before standby stays in front after wake', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: 'com.webos.app.hdmi1' }], [600, { appId: 'com.webos.app.hdmi1' }]]
    });
    try {
      await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.hdmi1'), 2000, 'HDMI after wake');
      await sleep(1100);
      assert.equal(tv.launches().length, 0);
    } finally {
      await tv.stop();
    }
  });

  test('Home+ already in front after wake cancels the return', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: HP }], [750, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.livetv'), 2000, 'Live TV after Home+');
      await sleep(1100);
      assert.equal(tv.launches().length, 0);
    } finally {
      await tv.stop();
    }
  });

  test('a quick HDMI selection after wake stays in front', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: 'com.webos.app.livetv' }],
        [850, { appId: 'com.webos.app.hdmi2' }]]
    });
    try {
      await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.hdmi2'), 2000, 'HDMI selected after wake');
      await sleep(1100);
      assert.equal(tv.launches().length, 0);
    } finally {
      await tv.stop();
    }
  });

  test('an explicit Live TV selection after wake cancels the return', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.livetv'), 2000, 'Live TV after wake');
      const result = await tv.svc.call('POST', '/api/control', { body: { action: 'input', value: 'com.webos.app.livetv' } });
      assert.equal(result.status, 200);
      await sleep(1100);
      assert.equal(tv.launches().length, 0);
    } finally {
      await tv.stop();
    }
  });

  test('an app launch request after wake cancels the return', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.livetv'), 2000, 'Live TV after wake');
      const result = await tv.svc.call('POST', '/api/launch', { body: { id: 'com.webos.app.livetv' } });
      assert.equal(result.status, 200);
      await sleep(1100);
      assert.equal(tv.launches().length, 0);
    } finally {
      await tv.stop();
    }
  });

  test('a recommendation title launch after wake cancels the return', async () => {
    const tv = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[120, { appId: HP }], [600, { appId: 'com.webos.app.livetv' }]]
    }, { HOMEPLUS_PREVIEW_RECOMMENDATIONS: '1' });
    try {
      const shelf = (await tv.svc.call('GET', '/api/featured?app=netflix')).json;
      assert.equal(shelf.kind, 'recommendations');
      await until(() => tv.said('getForegroundAppInfo', 'com.webos.app.livetv'), 2000, 'Live TV after wake');
      const result = await tv.svc.call('POST', '/api/launch', { body: { id: 'netflix', recommendationId: shelf.items[0].id } });
      assert.equal(result.json.returnValue, true);
      assert.ok(tv.lines().some((l) => l.uri.endsWith('/launch') && l.params.id === 'netflix' && l.params.replaceParams));
      await sleep(1100);
      assert.equal(tv.launches().length, 0, 'the selected title must not be replaced by Home+');
    } finally {
      await tv.stop();
    }
  });

  test('waking to another app leaves that app in front', async () => {
    const t = await start({
      getPowerState: [[100, { state: 'Active' }], [250, { state: 'Active Standby' }], [500, { state: 'Active' }]],
      getForegroundAppInfo: [[600, { appId: 'netflix' }]]
    });
    try {
      await until(() => t.said('getForegroundAppInfo', 'netflix'), 2000, 'Netflix after wake');
      await sleep(800);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('Home Button off leaves Live TV in front after wake', async () => {
    const t = await start({
      getPowerState: [[100, { state: 'Active' }], [700, { state: 'Active Standby' }], [950, { state: 'Active' }]],
      getForegroundAppInfo: [[500, { appId: HP }], [1050, { appId: 'com.webos.app.livetv' }]]
    });
    try {
      assert.equal((await t.svc.call('POST', '/api/home', { body: { mode: 'off' } })).json.mode, 'off');
      await until(() => t.said('getForegroundAppInfo', 'com.webos.app.livetv'), 2000, 'Live TV after wake');
      await sleep(800);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('Home+ not the home screen (Home Button off): not launched', async () => {
    const t = await start({ getForegroundAppInfo: [[3000, { appId: 'netflix' }], [3500, { appId: '' }]],
      getAppLifeEvents: [[3440, { event: 'stop', appId: 'netflix' }]] });
    try {
      assert.equal((await t.svc.call('POST', '/api/home', { body: { mode: 'off' } })).json.mode, 'off');
      await until(() => t.said('getForegroundAppInfo', ''), 6000, 'no app in front');
      await sleep(500);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('SAM bringing Home+ back from behind an app: the launcher hears it', async () => {
    const t = await start({ getForegroundAppInfo: [[1000, { appId: 'netflix' }]], getAppLifeEvents: [[2500, { event: 'launch', appId: HP }]] });
    try {
      await until(() => t.said('getForegroundAppInfo', 'netflix'), 4000, 'Netflix in front');
      assert.deepEqual(await events(t.svc, 4000), ['wake']);
    } finally {
      await t.stop();
    }
  });

  test('SAM launching Home+ while it is in front: nothing to tell', async () => {
    const t = await start({ getForegroundAppInfo: [[1000, { appId: HP }]], getAppLifeEvents: [[2500, { event: 'launch', appId: HP }]] });
    try {
      await until(() => t.said('getForegroundAppInfo', HP), 4000, 'Home+ in front');
      assert.equal(await events(t.svc, 2500), null);
    } finally {
      await t.stop();
    }
  });

  test('fresh install (before Home question): LG Home and app quits do not launch Home+', async () => {
    const t = await start({
      getForegroundAppInfo: [[600, { appId: 'com.webos.app.home' }], [900, { appId: 'netflix' }], [1200, { appId: '' }]],
      getAppLifeEvents: [[1150, { event: 'stop', appId: 'netflix' }]]
    }, {}, {});
    try {
      await until(() => t.said('getForegroundAppInfo', ''), 4000, 'no app in front');
      await sleep(500);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });

  test('after Remove Home+, pressing Home to go to LG Home does not bounce back to Home+', async () => {
    const t = await start({
      getForegroundAppInfo: [[1200, { appId: 'com.webos.app.home' }]]
    }, { HOMEPLUS_UNINSTALL_DELAY_MS: '60000' });
    try {
      const r = await t.svc.call('POST', '/api/uninstall');
      assert.equal(r.status, 200);
      await until(() => t.said('getForegroundAppInfo', 'com.webos.app.home'), 4000, 'LG Home in front');
      await sleep(500);
      assert.equal(t.launches().length, 0);
    } finally {
      await t.stop();
    }
  });
});
