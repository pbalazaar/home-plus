/* Home Chooser (github.com/webosbrew/home-chooser): one app that sets what the remote's Home button
 * opens, for every launcher (webosbrew/apps-repo#330). While it's installed the Home button is its, so
 * Home+ takes it no more (service.js): it doesn't open itself over LG Home, when an app quits, at power
 * on or at startup, it has no No Flash and no Default Home App, and its Home bind in LG Input Hook goes.
 * Home+ is one of Home Chooser's launchers by its appinfo's appCategory "home"; to be the one, Home+ asks
 * Home Chooser, which asks the owner ("Use Home+ as Home?").
 *
 * On webOS 4 and 6 to 9 Home Chooser also sets the compositor's key filter list (keyfilter.js), and
 * won't change one that changed since it last did, so there Home+'s key filter stays out of it: the
 * Settings and Input keys are LG Input Hook's to catch. On 5 and on 10 and later it doesn't touch the
 * list, and Home+'s filter may take those two keys (never Home).
 */
'use strict';
const fs = require('fs');
const path = require('path');
const { tn, problem } = require('./lang');

const ID = 'org.webosbrew.homechooser';

// The release's major, as Home Chooser reads it in /etc/starfish-release ("... release 9.2.1-2608
// (...)" is 9). 0 when there's none
function releaseMajor(text) {
  const m = /release (\d+)\.\d+\.\d+/.exec(String(text || ''));
  return m ? Number(m[1]) : 0;
}

// appsDir: the folder the TV's apps are installed in (Home+'s). releaseFile: /etc/starfish-release.
// onChange(installed): Home Chooser came or went, and at start when it's there. checkMs: how often it's
// looked for besides when the folder changes.
module.exports = function createHomeChooser({ luna, log, appsDir, releaseFile, onChange, checkMs = 60000 }) {
  /* (by a file of its package: an app's folders can outlive it) */
  const installed = () => fs.existsSync(path.join(appsDir, ID, 'appinfo.json'));
  let major = null; /* (the release doesn't change while the service runs) */
  function release() {
    if (major === null) {
      try { major = releaseMajor(fs.readFileSync(releaseFile, 'utf8')); } catch (e) { major = 0; }
    }
    return major;
  }
  // Home Chooser sets the compositor's key filter list on this TV (a release that can't be read counts
  // as one where it does)
  const ownsKeyFilters = () => installed() && !(release() === 5 || release() >= 10);

  let was = false, timer = null;
  function check() {
    const now = installed();
    if (now === was) return;
    was = now;
    log('Home Chooser', now ? 'is installed: it sets what the Home button opens' : 'was removed');
    Promise.resolve().then(() => onChange(now)).catch((e) => log('Home Chooser:', e.message));
  }
  // 0.5 s after the apps' folder changes; then each second while Home Chooser's folder is there without
  // its appinfo.json (an install that's still unpacking), for up to 30 s
  function soon(tries) {
    clearTimeout(timer);
    timer = setTimeout(() => {
      check();
      if (!was && tries < 30 && fs.existsSync(path.join(appsDir, ID))) soon(tries + 1);
    }, tries ? 1000 : 500);
    timer.unref();
  }
  let watcher = null, every = null;
  function start() {
    try {
      watcher = fs.watch(appsDir, { persistent: false }, () => soon(0)).on('error', () => {});
    } catch (e) { /* no such folder yet: the timer finds it */ }
    every = setInterval(check, checkMs);
    every.unref();
    check();
  }
  // no more looking (tests: before the folder goes. On Windows a watch on a folder that's being deleted
  // can keep its process from ending, persistent or not)
  function stop() {
    if (watcher) watcher.close();
    watcher = null;
    clearInterval(every);
    clearTimeout(timer);
  }
  // Asks Home Chooser to make appId the Home button's app: it opens and asks the owner. Nothing comes back
  // (the owner may say no), and it drops the request while it isn't set up yet or is busy.
  async function request(appId) {
    if (!installed()) throw new Error(tn('Home Chooser isn\'t installed'));
    const r = await luna('luna://com.webos.applicationManager/launch', { id: ID, params: { request: appId } });
    if (!r || r.returnValue === false) throw problem('Home Chooser didn\'t open: %s', (r && r.errorText) || 'no answer');
    log('Home Chooser asked to use', appId);
    return true;
  }
  return { installed, release, ownsKeyFilters, start, stop, request };
};
module.exports.ID = ID;
module.exports.releaseMajor = releaseMajor;
