/* Release checks and notices only. A release is installed in the Homebrew Channel, never from here. */
'use strict';
const release = require('./update-release');
const { compareVersions, plain, APP } = release;
const { tr, tn, shown } = require('./lang');

const DAY = 24 * 60 * 60 * 1000;
const RETRY = 60 * 60 * 1000;

function createUpdates(options) {
  const now = options.now || Date.now;
  const fetchRelease = options.fetchRelease || release.fetchRelease;
  let candidate = null, checking = false, timer = null, closed = false;
  let failed = null; /* why the last check failed, while that's what the notice says */
  // its title, summary and message are kept in English, and said in the language in use when they're asked for
  let view = { returnValue: true, currentVersion: options.version, upstreamVersion: '', phase: 'idle',
    automatic: false, prompt: false, ignoredVersion: '', title: tn('Home+ Updates'), summary: '', message: '' };

  function prefs() { return options.readConfig().updates || {}; }
  function save(values) {
    const config = options.readConfig();
    config.updates = Object.assign({}, config.updates, values);
    options.writeConfig(config);
  }
  function automatic() { return prefs().automatic === true; }
  function ignored(p) {
    const value = p.ignoredVersion;
    try { release.version(value); return value; } catch (e) { return ''; }
  }
  function state() {
    const p = prefs(), ignoredVersion = ignored(p);
    return Object.assign({}, view, { title: tr(view.title), summary: view.summary && tr(view.summary, view.upstreamVersion),
      message: failed ? plain(shown(failed)) : tr(view.message), automatic: p.automatic === true, ignoredVersion,
      prompt: !!candidate && !checking && p.automatic === true &&
        (!ignoredVersion || compareVersions(candidate.version, ignoredVersion) > 0) });
  }
  // A release kept in config.json by a Home+ that asked GitHub has no id: it doesn't count, and the next check replaces it
  function normalise(value) {
    if (!value || value.id !== APP) throw new Error(tn('Invalid Homebrew Channel release'));
    release.version(value.version);
    return { id: APP, version: value.version };
  }
  // The launcher shows these two lines over its Open Homebrew Channel button: "there" is the app it opens
  function show(value) {
    candidate = value;
    view = Object.assign({}, view, { upstreamVersion: value.version, phase: 'ready', title: tn('Home+ Update Available'),
      summary: tn('Home+ %s is in the Homebrew Channel.'), /* (the version above) */
      message: tn('To update, choose Home+ there and press Update.') });
  }
  async function check() {
    if (checking) return;
    checking = true;
    failed = null;
    view.phase = 'checking';
    view.message = tn('Checking releases');
    try {
      const value = normalise(await fetchRelease());
      if (compareVersions(value.version, options.version) <= 0) {
        candidate = null;
        view = Object.assign({}, view, { upstreamVersion: value.version, phase: 'idle', title: tn('Home+ Updates'),
          summary: '', message: tn('Home+ is up to date') });
      } else show(value);
      const at = now(); // read once: two readings can be a millisecond apart
      save({ lastCheck: at, nextCheck: at + DAY, cached: value });
    } catch (e) {
      candidate = null;
      failed = e;
      view = Object.assign({}, view, { phase: 'error', title: tn('Home+ Update Status'), summary: '', message: plain(e.message) });
      try { save({ nextCheck: now() + RETRY }); } catch (se) { /* keep error state without wedging checking */ }
    } finally {
      checking = false;
    }
  }

  try {
    const cached = normalise(prefs().cached);
    if (compareVersions(cached.version, options.version) > 0) show(cached);
  } catch (e) { /* Missing and old cache entries wait for an explicit or scheduled check. */ }

  async function act(body) {
    if (!body || typeof body !== 'object') throw new Error('Invalid update action');
    if (body.action === 'automatic') {
      if (typeof body.enabled !== 'boolean') throw new Error('Invalid automatic preference');
      save({ automatic: body.enabled, nextCheck: body.enabled ? 0 : prefs().nextCheck });
      return state();
    }
    if (body.action === 'check') { check().catch(() => {}); return state(); }
    if (body.action === 'keep') {
      if (!candidate || body.version !== candidate.version) throw new Error(tn('The current release has changed'));
      const ignoredVersion = ignored(prefs());
      if (!ignoredVersion || compareVersions(body.version, ignoredVersion) > 0) save({ ignoredVersion: body.version });
      return state();
    }
    throw new Error('Unknown update action');
  }

  function start() {
    if (timer || closed) return;
    const tick = () => {
      timer = null;
      if (closed) return;
      if (automatic() && now() >= (prefs().nextCheck || 0)) check().catch(() => {});
      timer = setTimeout(tick, RETRY);
      if (timer.unref) timer.unref();
    };
    timer = setTimeout(tick, options.startupDelay === undefined ? 30000 : options.startupDelay);
    if (timer.unref) timer.unref();
  }

  return { state, act, start, close() { closed = true; clearTimeout(timer); timer = null; } };
}

module.exports = { createUpdates, compareVersions };
