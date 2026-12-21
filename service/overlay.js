/* The Control Center over other apps: system-UI launch lifecycle, live video frame capture for its
 * Liquid Glass, and Home Chooser close-before-launch deferral. Extracted from service.js; must run
 * on Node 8.12.0+ (webOS 5–6 and 22–26). */
'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const inputLaunch = require('./control').inputLaunch;

const SYSUI = 'luna://com.webos.service.systemUIManager';
const OVERLAY_ID = 'com.github.pbalazaar.homeplus.cc';
const DEFAULT_HOME_TARGETS = ['recents', 'accessibility', 'settings', 'general', 'accounts', 'about', 'updates'];
const PANEL = { x0: 0.75, x1: 0.98, y0: 0.04, y1: 0.93 }; /* where the panel is (ControlCenterView.qml) */

const settle = (promise, ms) => new Promise((resolve, reject) => {
  const timer = setTimeout(() => resolve(null), ms);
  promise.then((v) => { clearTimeout(timer); resolve(v); }, (e) => { clearTimeout(timer); reject(e); });
});
const sleep = (ms) => new Promise((done) => setTimeout(done, ms));

module.exports = function createOverlay(opts) {
  const {
    appDir, nativeId, port, token, appMgr, settingsApps,
    luna, log, readConfig, lang, png, remove, control, homeChooser, picCapture,
    settingsKeyState, keyState, inputKey, apiRunning, imageFile, emit, clearWake,
    isUninstalling, getLastForeground, quickSettings, inputPicker
  } = opts;
  const homeTargets = opts.homeTargets || DEFAULT_HOME_TARGETS;
  const stateForPrefs = opts.stateForPrefs || ((prefs) => ({
    clock24: !!prefs.clock24,
    reduceMotion: !!prefs.reduceMotion,
    reduceTransparency: !!prefs.reduceTransparency,
    sounds: prefs.sounds !== false
  }));
  const wantsFrames = opts.wantsFrames || ((prefs) => !(prefs && (prefs.reduceTransparency || prefs.highContrast)));

  const OVERLAY_QML = path.join(appDir, 'qml', 'ControlCenter.qml');
  const OVERLAY_OPENED_TIMEOUT_MS = Number(opts.openedTimeoutMs || process.env.HOMEPLUS_OVERLAY_OPENED_TIMEOUT_MS) || 3000; /* tests: shorter */
  const HOME_CHOOSER_CLOSE_TIMEOUT_MS = Number(opts.homeChooserCloseMs || process.env.HOMEPLUS_HOME_CHOOSER_CLOSE_MS) || 1200; /* tests: shorter */
  const HOME_CHOOSER_EXIT_DELAY_MS = opts.homeChooserExitDelayMs !== undefined
    ? Math.max(0, Number(opts.homeChooserExitDelayMs) || 0)
    : process.env.HOMEPLUS_HOME_CHOOSER_EXIT_DELAY_MS !== undefined
      ? Math.max(0, Number(process.env.HOMEPLUS_HOME_CHOOSER_EXIT_DELAY_MS) || 0)
      : 60;
  const FRAMES_IN = opts.framesIn || process.env.HOMEPLUS_FRAMES_DIR || os.tmpdir(); /* tests: elsewhere */
  const CAPTURE_TIMEOUT_MS = Number(opts.captureTimeoutMs || process.env.HOMEPLUS_CAPTURE_TIMEOUT_MS) || 3000; /* tests: less */
  const CAPTURE_MS = 1000 / (Number(opts.captureRate || process.env.HOMEPLUS_CAPTURE_RATE) || 10); /* tests: override */
  const RETRY_MS = (opts.captureRetryMs || process.env.HOMEPLUS_CAPTURE_RETRY_MS || '1500,3000,5000').split(',').map(Number); /* tests: shorter */

  let overlayOpen = false;
  let overlayShown = false; /* true once ControlCenter.qml reports event: 'opened' */
  let overlayFallbackSent = false; /* avoids double-fallback if failed arrives after the opened-timeout */
  let overlayOpenedTimer = null;
  let pendingHomeChooser = null; /* { timer, delayTimer, flushed }: deferred Home Chooser request while overlay closes */
  let overlayGen = 0; /* counts each open, and each thing that cancels one on its way (another app in front) */
  let overlayLaunchGen = 0; /* generation currently awaiting systemUIManager/launch */
  let overlayOpenedGen = 0; /* early event: 'opened' received while launch was still awaiting its reply */
  let overlayClosedGen = 0; /* early event: 'closed' received while launch was still awaiting its reply */
  let overlayFailedGen = 0; /* early event: 'failed' received while launch was still awaiting its reply */
  let overlayBusy = false; /* an open on its way */
  let overlayAsked = 0; /* when it was asked for: how long it takes to show is logged */
  let overlayInputs = []; /* the inputs it offered: the only apps it may open */
  let overlayList = ''; /* opened on a list of its own ('inputs': the Input key): if it fails, LG's picker for it */
  let overlayFrames = ''; /* the open panel's frames' folder (none with solid panels) */
  let preloadTimer = null;

  const framesDir = () => fs.mkdtempSync(path.join(FRAMES_IN, 'homeplus-cc-')); /* new, root's, 0700 */
  const frameFile = (dir) => (dir ? 'file://' + path.join(dir, 'frame.png') : '');
  if (!opts.skipStaleCleanup) {
    try { /* left by a service that stopped (only its own) */
      for (const f of fs.readdirSync(FRAMES_IN).filter((name) => /^homeplus-cc-/.test(name))) {
        const p = path.join(FRAMES_IN, f), st = fs.lstatSync(p);
        if (st.isDirectory() && process.getuid && st.uid === process.getuid()) remove.rmSync(p, { recursive: true, force: true });
      }
    } catch (e) { /* nothing there */ }
  }

  function clearOverlayOpenedTimer() {
    if (overlayOpenedTimer) clearTimeout(overlayOpenedTimer);
    overlayOpenedTimer = null;
  }

  function cancelPendingHomeChooser() {
    if (!pendingHomeChooser) return;
    clearTimeout(pendingHomeChooser.timer);
    clearTimeout(pendingHomeChooser.delayTimer);
    pendingHomeChooser = null;
  }

  function runPendingHomeChooser() {
    if (isUninstalling()) return;
    homeChooser.request(nativeId).catch((e) => log('Home Chooser:', e.message));
  }

  // Home Button inside the Control Center overlay when Home Chooser is installed: Home Chooser opens
  // a transparent overlay window of its own, which stayed under our panel when launched before it closed.
  // Defer homeChooser.request(nativeId) until event: 'closed' arrives (with a safety timer if missed).
  function deferHomeChooser() {
    if (!homeChooser.installed()) throw new Error(lang.tn("Home Chooser isn't installed"));
    cancelPendingHomeChooser();
    const pending = pendingHomeChooser = { timer: null, delayTimer: null, flushed: false };
    pending.timer = setTimeout(() => {
      if (pendingHomeChooser !== pending) return;
      pendingHomeChooser = null;
      log('Home Chooser: overlay close event missed; closing overlay and asking Home Chooser');
      close();
      runPendingHomeChooser();
    }, HOME_CHOOSER_CLOSE_TIMEOUT_MS);
    if (pending.timer.unref) pending.timer.unref();
  }

  function flushPendingHomeChooser() {
    if (!pendingHomeChooser || pendingHomeChooser.flushed) return;
    const pending = pendingHomeChooser;
    pending.flushed = true;
    clearTimeout(pending.timer);
    pending.timer = null;
    if (HOME_CHOOSER_EXIT_DELAY_MS === 0) {
      pendingHomeChooser = null;
      setImmediate(runPendingHomeChooser);
      return;
    }
    pending.delayTimer = setTimeout(() => {
      if (pendingHomeChooser !== pending) return;
      pendingHomeChooser = null;
      runPendingHomeChooser();
    }, HOME_CHOOSER_EXIT_DELAY_MS);
    if (pending.delayTimer.unref) pending.delayTimer.unref();
  }

  // Each change of the glass's picture (a new frame, or none: the glass is clear) has a number. The
  // panel asks for the next ({"event": "frame", "after": n}, POST /api/overlay), and the answer waits
  // for it (or 2 s): a frame shows as soon as it's taken, not when the panel next looks for one.
  let frameN = 0, framePicture = false;
  const frameWaiters = new Set();
  function frameChanged(picture) {
    frameN++;
    framePicture = picture;
    for (const wake of frameWaiters) wake();
  }
  function nextFrame(after) {
    return new Promise((resolve) => {
      let timer = null;
      const answer = () => {
        clearTimeout(timer);
        frameWaiters.delete(answer);
        resolve({ returnValue: true, n: frameN, picture: framePicture });
      };
      if (frameN > after) return answer();
      timer = setTimeout(answer, 2000);
      frameWaiters.add(answer);
    });
  }

  // Its glass shows the picture behind it, blurred: first a snapshot of the screen as it opens, then,
  // while it's open, a small frame of the video (VIDEO: without any graphics, so not the Control Center
  // itself) up to ten times a second (paced by the TV's own capture speed). With no frame, the glass is
  // clear. The TV takes one capture at a time, whoever asks: an opening's snapshot, its frames of the
  // video, the next opening's (a call it hasn't answered may still be taking its picture). One that hasn't
  // answered in 3 s gets no frame, but the next still waits for its answer (luna gives up after 15 s),
  // and what it writes then is deleted. Each has a file of its own, in its opening's folder; a folder
  // goes once what's being taken into it has come.
  let captureFree = Promise.resolve(); /* the last capture asked for has answered, or wasn't taken */
  let captureAt = 0, captureN = 0; /* when the last one started; how many there have been */

  async function capture(dir, method, go) {
    const file = path.join(dir, `capture-${++captureN}.png`), before = captureFree;
    let free;
    captureFree = new Promise((done) => { free = done; });
    await before;
    if (!go()) {
      free();
      return { file, r: { returnValue: false, errorText: 'not taken' } };
    }
    captureAt = Date.now();
    const answer = luna('luna://com.webos.service.capture/executeOneShot', { path: file, method, format: 'PNG', width: 96, height: 54 });
    answer.then(free, free);
    const r = await settle(answer, CAPTURE_TIMEOUT_MS);
    const drop = () => remove.rm(file, { force: true }, () => {});
    if (!r) answer.then(drop, drop); /* given up on: whatever it writes goes */
    return { file, r };
  }
  const dropFrames = (dir) => captureFree.then(() => remove.rm(dir, { recursive: true, force: true }, () => {}));

  // a small picture of the screen (DISPLAY) or the video (VIDEO) into dir/frame.png, whole or not at
  // all, taken if go() says so once the TV is free, and kept if live() still says so when it comes:
  // 'picture'; 'same' as the one on show (not shown again: a still screen, a paused video); 'dark'
  // (not kept) if it's black where the panel is; else why there's none
  let shown = null; /* the frame on show: its folder and its bytes */
  async function grab(dir, method, go, live) {
    let file = '';
    try {
      const c = await capture(dir, method, go);
      file = c.file;
      if (!c.r || !c.r.returnValue) return (c.r && c.r.errorText) || 'no answer';
      if (!live()) return 'too late'; /* (it closed, or opened again, meanwhile) */
      const bytes = fs.readFileSync(file);
      if (shown && shown.dir === dir && bytes.equals(shown.bytes)) return 'same';
      if (png.brightness(bytes, PANEL) < 24) return 'dark';
      fs.renameSync(file, path.join(dir, 'frame.png'));
      shown = { dir, bytes };
      frameChanged(true);
      return 'picture';
    } catch (e) {
      return e.message;
    } finally {
      if (file) remove.rmSync(file, { force: true }); /* (unless it's the frame now) */
    }
  }

  let framesLoop = Promise.resolve();
  let frameBlur = false; /* Blur Over Video, as it is now: it can change in the panel's Settings */

  // waits ms, or less if live() says it's over: closed, or there's something else to do (looked at every 25 ms)
  async function nap(ms, live) {
    for (const end = Date.now() + ms; live() && Date.now() < end;) await sleep(Math.min(end - Date.now(), 25));
  }

  async function captureFrames(gen, dir, snapshot) {
    const live = () => overlayOpen && gen === overlayGen;
    const until = Date.now() + 5 * 60000; /* in case it's never said to have closed */
    let video = false; /* the frame on show is the video's, not the snapshot */
    let blur = false, paused = false; /* Blur Over Video, as it's been acted on; PicCap's capture, for it */
    let pausedAt = 0; /* the try it was paused before */
    let wait = 0, none = 0, slow = 0; /* before the next try; tries in a row with no picture, and long waits after them */
    try {
      const screen = await snapshot;
      for (let n = 0; ; n++) {
        if (blur !== frameBlur && live()) { /* (and whenever it's changed in the panel's Settings) */
          blur = frameBlur;
          if (blur && picCapture) paused = await picCapture.pause();
          else if (paused) {
            picCapture.resume();
            paused = false;
          }
          pausedAt = n;
          wait = 0;
        }
        await nap(Math.max(wait, captureAt + CAPTURE_MS - Date.now()), () => live() && blur === frameBlur);
        if (!live() || Date.now() > until) break;
        const got = await grab(dir, 'VIDEO', live, live); /* none (no video playing): the snapshot stays */
        if (!live()) break;
        if (!n) log('control center frames: the screen', screen, '- the video', got, paused ? '(PicCap paused)' : '');
        if (got === 'picture' || got === 'same') {
          video = true;
          wait = none = slow = 0;
          continue;
        }
        if (video) { /* the video went dark, or can't be captured now: clear glass, over what's there */
          remove.rmSync(path.join(dir, 'frame.png'), { force: true });
          shown = null;
          frameChanged(false);
          video = false;
        }
        none++;
        wait = (got === 'dark' && none <= 3) || (paused && n - pausedAt < 10) ? 150 : RETRY_MS[Math.min(slow++, RETRY_MS.length - 1)];
      }
    } catch (e) {
      log('control center frames:', e.message);
    } finally {
      if (paused) picCapture.resume();
      if (gen === overlayGen) frameChanged(false); /* (the panel's waiting asks are answered; a newer one's frames are its own) */
      if (shown && shown.dir === dir) shown = null;
      dropFrames(dir);
    }
  }

  // Solid-panel mode turned off in Settings of an open panel that had no frames: start them now
  // (without a DISPLAY snapshot, which would capture the panel itself).
  function startFrames() {
    if (!overlayOpen || overlayFrames) return;
    const dir = overlayFrames = framesDir(), gen = overlayGen;
    framesLoop = framesLoop.then(() => captureFrames(gen, dir, 'not taken'));
  }

  function syncFrames(prefs) {
    if (wantsFrames(prefs)) startFrames();
  }

  // The compositor keeps every QML file it has loaded, by its address, until the TV restarts; so each
  // version of the files gets addresses of its own: a link to the folder named for their time.
  function overlayMain() {
    const dir = path.dirname(OVERLAY_QML);
    const t = Math.max(...fs.readdirSync(dir).filter((f) => f.endsWith('.qml')).map((f) => fs.statSync(path.join(dir, f)).mtimeMs));
    const name = `qml-${Math.floor(t).toString(36)}`;
    for (const f of fs.readdirSync(appDir)) { /* older versions' links */
      if (/^qml-/.test(f) && f !== name && fs.lstatSync(path.join(appDir, f)).isSymbolicLink()) fs.unlinkSync(path.join(appDir, f));
    }
    try { fs.symlinkSync('qml', path.join(appDir, name)); } catch (e) { if (e.code !== 'EEXIST') throw e; }
    return `file://${path.join(appDir, name, 'ControlCenter.qml')}`;
  }

  // The panel's own words in the language in use (none in English): it can't read a language's file, so they
  // go with each launch. Which texts are its own is read out of its QML, again when the files change (main
  // names them by their time).
  let overlayTexts = [], overlayTextsOf = '';
  function overlayWords(main) {
    if (lang.tag() === 'en') return null;
    if (overlayTextsOf !== main) {
      overlayTexts = lang.qmlTexts(path.dirname(OVERLAY_QML));
      overlayTextsOf = main;
    }
    return lang.words(overlayTexts);
  }

  // false: cancelled on the way (another app came to the front). list: 'inputs' opens it on them alone
  async function open(list = '') {
    if (!fs.existsSync(OVERLAY_QML)) throw new Error('not installed');
    const closing = overlayOpen && overlayShown; /* a second Settings press while on screen closes it */
    clearOverlayOpenedTimer();
    cancelPendingHomeChooser();
    const gen = ++overlayGen;
    overlayBusy = true;
    overlayAsked = Date.now();
    overlayList = list;
    overlayFallbackSent = false;
    let frames = '', asked = false, opened = false, over = false; /* its frames' folder; the panel asked for; on screen; not to be */
    const live = () => gen === overlayGen && !over && (!opened || overlayOpen); /* (not closed, nor opened again) */
    try {
      const prefs = readConfig().prefs || {}; /* the launcher's: its clock, Settings -> Control Center and Accessibility */
      frames = wantsFrames(prefs) ? framesDir() : ''; /* solid panels: no frames */
      framePicture = false;
      frameBlur = !!prefs.ccBlurVideo;
      const snapshot = frames && grab(frames, 'DISPLAY', () => live() && !asked, live);
      const state = await control.state();
      if (gen !== overlayGen) return false;
      overlayInputs = (state.inputs || []).map((i) => i.appId);
      Object.assign(state, stateForPrefs(prefs));
      if (fs.existsSync('/tmp/homeplus-cc-fps')) state.debugFps = true; /* its frame rate, on screen */
      asked = true;
      overlayLaunchGen = gen;
      const main = overlayMain(), words = overlayWords(main);
      const r = await luna(SYSUI + '/launch', {
        appId: OVERLAY_ID, main, windowType: '_WEBOS_SYSTEM_UI_TYPE_OVERLAY', defaultWindowType: 'overlay',
        /* the API: the compositor may only call LG's services over luna */
        params: Object.assign({ state, port, token, frame: frameFile(frames), list }, words && { words })
      });
      if (!r || r.returnValue === false) throw new Error((r && r.errorText) || "the TV didn't open it");
      if (gen !== overlayGen) { /* another app came to the front while it opened */
        luna(SYSUI + '/closeByAppId', { appId: OVERLAY_ID });
        return false;
      }
      if (overlayClosedGen === gen || overlayFailedGen === gen) {
        /* Panel already reported closed or failed before systemUIManager/launch replied. */
        return true;
      }
      overlayOpen = opened = true;
      overlayShown = overlayOpenedGen === gen;
      overlayFrames = frames;
      if (frames) framesLoop = framesLoop.then(() => captureFrames(gen, frames, snapshot));
      if (!closing && !overlayShown) {
        overlayOpenedTimer = setTimeout(() => {
          overlayOpenedTimer = null;
          if (isUninstalling() || !overlayOpen || overlayShown || gen !== overlayGen) return;
          log('control center overlay: never reported opened; falling back');
          overlayOpen = false;
          overlayShown = false;
          overlayAsked = 0;
          overlayFrames = '';
          overlayFallbackSent = true;
          frameChanged(false);
          overlayGen++; /* stops captureFrames (whose finally cleans up framesDir and resumes PicCap) */
          luna(SYSUI + '/closeByAppId', { appId: OVERLAY_ID });
          (overlayList === 'inputs' ? inputPicker() : quickSettings()).catch((e) => log('control center overlay fallback failed:', e.message));
        }, OVERLAY_OPENED_TIMEOUT_MS);
        if (overlayOpenedTimer.unref) overlayOpenedTimer.unref();
      }
      return true;
    } finally {
      if (overlayLaunchGen === gen) overlayLaunchGen = 0;
      overlayBusy = false;
      over = !opened;
      if (frames && over) dropFrames(frames); /* (cancelled, refused, or a mistake) */
    }
  }

  async function againInput() {
    await luna(SYSUI + '/launch', {
      appId: OVERLAY_ID, main: overlayMain(), windowType: '_WEBOS_SYSTEM_UI_TYPE_OVERLAY',
      defaultWindowType: 'overlay', params: { again: 'input', port, token }
    });
  }

  // LG's compositor compiles a system UI's QML the first time it opens (~250 ms more): when the Settings
  // key opens the Control Center, have it compiled once, unseen, a little after the service starts.
  function preloadOverlay() {
    if (isUninstalling() || !fs.existsSync(OVERLAY_QML) || !(settingsKeyState().on || keyState(inputKey).on) || !process.getuid || process.getuid() !== 0) return;
    if (overlayOpen || overlayBusy) return; /* (it would close it) */
    luna(SYSUI + '/launch', {
      appId: OVERLAY_ID, main: overlayMain(), windowType: '_WEBOS_SYSTEM_UI_TYPE_OVERLAY', defaultWindowType: 'overlay',
      params: { preload: true }
    }).then((r) => log('control center overlay: preloaded', r && r.returnValue === false ? r.errorText : ''));
  }

  function startPreload() {
    if (!process.env.HOMEPLUS_PREVIEW && !preloadTimer) {
      preloadTimer = setTimeout(preloadOverlay, 20000);
      if (preloadTimer.unref) preloadTimer.unref();
    }
  }

  function close() {
    clearOverlayOpenedTimer();
    overlayLaunchGen = 0;
    overlayGen++; /* also one still on its way */
    if (!overlayOpen) return;
    overlayOpen = false;
    overlayShown = false;
    overlayFrames = '';
    luna(SYSUI + '/closeByAppId', { appId: OVERLAY_ID });
  }

  function stop() {
    clearTimeout(preloadTimer);
    preloadTimer = null;
    clearOverlayOpenedTimer();
    cancelPendingHomeChooser();
    overlayLaunchGen = 0;
    overlayGen++;
    overlayOpen = false;
    overlayShown = false;
    overlayFrames = '';
  }

  // Recents, as the panel shows them: each app's icon as a file (an Image there can't send the API's token)
  async function overlayRecents() {
    const apps = await Promise.all((await apiRunning()).apps.map(async (a) => {
      const icon = a.icon && await imageFile('icon', a.id);
      return { id: a.id, title: a.title, color: a.color, icon: icon ? `file://${encodeURI(icon)}` : '' };
    }));
    return { returnValue: true, apps, front: getLastForeground() };
  }

  // What it may open: what it offers, which are the inputs, LG's settings apps and Recents
  async function overlayOffers(id) {
    return overlayInputs.includes(id) || settingsApps.some(([app]) => app === id) || (await apiRunning()).apps.some((a) => a.id === id);
  }

  // What it asks for (POST /api/overlay): {"event": "open", "target": "network" or one of homeTargets}, or
  // {"event": "open", "app"} for an app it offered; {"event": "recents"}, the apps for its Recents;
  // {"event": "opened"} (on screen) and {"event": "closed"}; and {"event": "failed", "error"}, when its
  // panel didn't load: LG's Quick Settings instead.
  async function event(p) {
    if (p.event === 'frame') return nextFrame(Number(p.after) || 0); /* (answered when there's a newer one) */
    if (p.event === 'recents') return overlayRecents();
    if (p.event === 'opened') {
      clearOverlayOpenedTimer();
      if (overlayLaunchGen && overlayLaunchGen === overlayGen) overlayOpenedGen = overlayGen;
      if (overlayOpen) overlayShown = true;
      if (overlayAsked) log('control center overlay: on screen', Date.now() - overlayAsked, 'ms after the key');
      overlayAsked = 0;
    } else if (p.event === 'closed') {
      clearOverlayOpenedTimer();
      if (overlayLaunchGen && overlayLaunchGen === overlayGen) overlayClosedGen = overlayGen;
      overlayOpen = false;
      overlayShown = false;
      overlayFrames = '';
      flushPendingHomeChooser();
    } else if (p.event === 'failed') {
      clearOverlayOpenedTimer();
      if (overlayLaunchGen && overlayLaunchGen === overlayGen) overlayFailedGen = overlayGen;
      overlayOpen = false;
      overlayShown = false;
      overlayFrames = '';
      log('control center overlay failed:', String(p.error || '').replace(/\s+/g, ' ').slice(0, 300));
      if (!overlayFallbackSent) {
        overlayFallbackSent = true;
        await (overlayList === 'inputs' ? inputPicker() : quickSettings());
      }
    } else if (p.event === 'open' && p.app) {
      if (!(await overlayOffers(p.app))) throw new Error(`not an app it offered: ${p.app}`);
      clearWake();
      await luna(appMgr + '/launch', inputLaunch(p.app));
    } else if (p.event === 'open' && p.target === 'network') { /* as LG's Quick Settings open it */
      await luna(appMgr + '/launch', { id: 'com.webos.app.firstuse-overlay', params: { target: 'network' } });
    } else if (p.event === 'open' && homeTargets.includes(p.target)) {
      emit(p.target); /* the launcher opens it once it's in front */
      await luna(appMgr + '/launch', { id: nativeId });
    } else {
      throw new Error('not something the Control Center does');
    }
  }

  return {
    isOpen: () => overlayOpen,
    frameFile: () => (overlayOpen ? frameFile(overlayFrames) : ''),
    setFrameBlur: (on) => { frameBlur = !!on; },
    open,
    againInput,
    close,
    event,
    startFrames,
    syncFrames,
    deferHomeChooser,
    startPreload,
    stop
  };
};
