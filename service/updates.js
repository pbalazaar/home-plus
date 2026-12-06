/* Release checks and notices only. Installing a release is a separate feature. */
'use strict';
const release = require('./update-release');
const { compareVersions, plain, UPSTREAM } = release;

const DAY = 24 * 60 * 60 * 1000;
const RETRY = 60 * 60 * 1000;

function createUpdates(options) {
  const now = options.now || Date.now;
  const fetchRelease = options.fetchRelease || release.fetchRelease;
  let candidate = null, checking = false, timer = null, closed = false;
  let view = { returnValue: true, currentVersion: options.version, upstreamVersion: '', phase: 'idle',
    automatic: false, prompt: false, ignoredVersion: '', title: 'Home+ Updates', summary: '', notes: '', message: '' };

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
    return Object.assign({}, view, { automatic: p.automatic === true, ignoredVersion,
      prompt: !!candidate && !checking && p.automatic === true &&
        (!ignoredVersion || compareVersions(candidate.version, ignoredVersion) > 0) });
  }
  function normalise(value) {
    if (!value || value.repository !== UPSTREAM || value.tag !== 'v' + value.version) throw new Error('Invalid upstream release');
    release.version(value.version);
    return { repository: UPSTREAM, version: value.version, tag: value.tag, notes: plain(value.notes) };
  }
  function show(value) {
    candidate = value;
    view = Object.assign({}, view, { upstreamVersion: value.version, phase: 'ready', title: 'Home+ Update Available',
      summary: 'Official Home+ ' + value.version + ' is available.', notes: value.notes, message: '' });
  }
  async function check() {
    if (checking) return;
    checking = true;
    view.phase = 'checking';
    view.message = 'Checking releases';
    try {
      const value = normalise(await fetchRelease());
      if (compareVersions(value.version, options.version) <= 0) {
        candidate = null;
        view = Object.assign({}, view, { upstreamVersion: value.version, phase: 'idle', title: 'Home+ Updates',
          summary: '', notes: value.notes, message: 'Home+ is up to date' });
      } else show(value);
      save({ lastCheck: now(), nextCheck: now() + DAY, cached: value });
    } catch (e) {
      candidate = null;
      view = Object.assign({}, view, { phase: 'error', title: 'Home+ Update Status', summary: '', notes: '', message: plain(e.message) });
      save({ nextCheck: now() + RETRY });
    }
    checking = false;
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
    if (body.action === 'check') { check(); return state(); }
    if (body.action === 'keep') {
      if (!candidate || body.version !== candidate.version) throw new Error('The current release has changed');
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
      if (automatic() && now() >= (prefs().nextCheck || 0)) check();
      timer = setTimeout(tick, RETRY);
      if (timer.unref) timer.unref();
    };
    timer = setTimeout(tick, options.startupDelay === undefined ? 30000 : options.startupDelay);
    if (timer.unref) timer.unref();
  }

  return { state, act, start, close() { closed = true; clearTimeout(timer); timer = null; } };
}

module.exports = { createUpdates, compareVersions };
