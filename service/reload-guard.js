/* LG's Quick Settings and Input picker opening by themselves when the compositor rebuilds its key filters.
 * A change to configd's com.webos.surfacemanager.keyFilters (Home+'s filter going in or out, Home Chooser's
 * list) makes LG's compositor build all its filters again (StarfishKeyFilter.qml), and LG's appLaunch.js,
 * started again, preloads both (systemUIManager/launch with "reason": "preload", in initAfterProfile). A
 * preload stays hidden, except when Quick Settings' view loads before the preload reaches it: then it takes
 * itself for opened and shows (QuickSettingsMain.qml, Containers/RootView.qml). Seen on the C3 (webOS 23)
 * when the TV came on and after an update of Home+, as Home+'s filter went into the list. So for a while
 * after a rebuild, one that comes on screen unasked (no Settings or Input key that Home+ heard, no launch of
 * its own) is closed again, once a rebuild: LG's systemUIManager/getForegroundAppInfo says which system UIs
 * are on screen, each time that changes. A key LG takes itself (Home Chooser's list, LG Input Hook's
 * fallbacks) in that while looks the same, and is closed too: it's pressed again.
 */
'use strict';

const SYSUI = 'luna://com.webos.service.systemUIManager';
const QUICK_SETTINGS = 'com.webos.app.quicksettings';
const INPUT_PICKER = 'com.webos.app.quickinputpicker';
const PANELS = { [QUICK_SETTINGS]: "LG's Quick Settings", [INPUT_PICKER]: "LG's Input picker" };
const WATCH_MS = 8000; /* after a rebuild (the view loads ~0.3 s after the preload on an idle C3; later as the TV starts) */
const ASKED_MS = 3000; /* a key Home+ heard, or its own launch, this recently: the owner's */

// luna(uri, params): a call's answer. subscribe(uri, params): webos-service's subscription.
module.exports = function createReloadGuard({ luna, subscribe, log, now = Date.now }) {
  const armed = {}; /* panel: until when one coming on screen is closed */
  const asked = {}; /* panel: when it was last asked for */
  let since = 0, why = ''; /* the last rebuild, and what it was */
  let shown = null; /* the system UIs on screen, as LG last said (null: it hasn't yet) */
  let refused = ''; /* why LG didn't say, said once in the log */

  function onScreen(apps) {
    const ids = apps.map((a) => a && a.appId).filter(Boolean);
    const before = shown;
    shown = ids;
    if (!before) return; /* (what's there as Home+ starts watching was there before) */
    for (const id of ids) {
      if (before.indexOf(id) >= 0 || !PANELS[id] || !(now() < (armed[id] || 0))) continue;
      if (now() - (asked[id] || -Infinity) < ASKED_MS) continue;
      armed[id] = 0; /* (once a rebuild: one more is the owner's) */
      log(`key filters rebuilt: ${PANELS[id]} came on screen by itself ${now() - since} ms after ${why}; closing it`);
      luna(SYSUI + '/closeByAppId', { appId: id }).then((r) => {
        if (!r || r.returnValue === false) log(`key filters rebuilt: ${PANELS[id]} didn't close:`, (r && r.errorText) || 'no answer');
      });
    }
  }

  function watch() {
    let over = false;
    const again = (ms) => {
      if (over) return;
      over = true;
      shown = null;
      const t = setTimeout(watch, ms);
      if (t.unref) t.unref(); /* (the service's server keeps it running) */
    };
    try {
      const sub = subscribe(SYSUI + '/getForegroundAppInfo', { subscribe: true });
      sub.on('response', (m) => {
        const p = (m && m.payload) || {};
        if (Array.isArray(p.foregroundAppInfo)) {
          refused = '';
          return onScreen(p.foregroundAppInfo);
        }
        if (p.returnValue !== false) return;
        const text = String(p.errorText || 'refused');
        if (text !== refused) log("LG's system UIs on screen: can't watch them:", text); /* (a TV without the method: asked again each minute) */
        refused = text;
        again(60000); /* (before the cancel, which may say 'cancel' at once) */
        try { sub.cancel(); } catch (e) { /* gone already */ }
      });
      sub.on('cancel', () => again(3000));
    } catch (e) {
      log("LG's system UIs on screen: watch failed", e.message);
      again(10000);
    }
  }

  return {
    start: watch,
    // the compositor rebuilds its key filters now (what: for the log)
    rebuilt(what) {
      since = now();
      why = what;
      for (const id of Object.keys(PANELS)) armed[id] = since + WATCH_MS;
    },
    // the owner asked for this panel (its key, through Home+), or Home+ opens it itself
    asked(appId) {
      asked[appId] = now();
    }
  };
};

module.exports.QUICK_SETTINGS = QUICK_SETTINGS;
module.exports.INPUT_PICKER = INPUT_PICKER;
module.exports.WATCH_MS = WATCH_MS;
