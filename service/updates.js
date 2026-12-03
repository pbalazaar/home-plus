/* A checked release still needs an exact foreground confirmation before installation. */
'use strict';
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const release = require('./update-release');
const { compareVersions, plain, UPSTREAM } = release;

const DAY = 24 * 60 * 60 * 1000;
const RETRY = 60 * 60 * 1000;
const hash = value => crypto.createHash('sha256').update(value).digest('hex');

// Called only by the live service, synchronously with its other config writers.
// The detached installer never replaces config.json, including during recovery.
function restoreConfig(state, writeConfig, suspendDefault) {
  const saved = JSON.parse(fs.readFileSync(state.configBackup, 'utf8'));
  if (!saved || typeof saved !== 'object' || Array.isArray(saved)) throw new Error('Recovery config snapshot is unusable');
  let config;
  try { config = JSON.parse(fs.readFileSync(state.configPath, 'utf8')); }
  catch (e) { if (e.code !== 'ENOENT' && !(e instanceof SyntaxError)) throw e; }
  if (!config || typeof config !== 'object' || Array.isArray(config)) config = saved;
  for (const key of ['homeMode', 'homeOverride']) {
    if (Object.prototype.hasOwnProperty.call(saved, key)) config[key] = saved[key];
    else delete config[key];
  }
  if (suspendDefault && state.defaultHome) { config.defaultHomeEnabled = false; config.homeOverride = false; }
  writeConfig(config);
}

function createUpdates(options) {
  const now = options.now || Date.now;
  const fetchRelease = options.fetchRelease || release.fetchRelease;
  let candidate = null, checking = false, installing = false, timer = null, closed = false, cacheValid = false;
  let view = { returnValue: true, currentVersion: options.version, upstreamVersion: '', phase: 'idle',
    automatic: false, prompt: false, ignoredVersion: '', confirmation: '', title: 'Home+ Updates', summary: '', notes: '',
    warning: 'Installed copy unverified. Replacement drops custom code.', message: '', canInstallUpstream: false, progress: '' };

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
  function transaction() {
    try {
      const value = JSON.parse(fs.readFileSync(path.join(options.stateDir, 'transaction.json'), 'utf8'));
      if (value.schemaVersion !== 1 || typeof value.active !== 'boolean') throw new Error('Invalid recovery state');
      return value;
    } catch (e) {
      return e.code === 'ENOENT' ? null : { active: true, phase: 'recovering', message: 'Update recovery state is unreadable. The previous backup has been retained.' };
    }
  }
  function busy() { const value = transaction(); return installing || !!(value && value.active); }
  function state() {
    const p = prefs(), ignoredVersion = ignored(p), tx = transaction();
    const result = Object.assign({}, view, { automatic: p.automatic === true, ignoredVersion,
      prompt: !!candidate && !checking && !busy() && p.automatic === true &&
        (!ignoredVersion || compareVersions(candidate.version, ignoredVersion) > 0) });
    if (tx && (tx.active || view.phase === 'installing' || !candidate)) {
      result.phase = tx.phase === 'uncertain' ? 'recovering' : ['prepared', 'verifying', 'awaiting-entry', 'restoring-home'].includes(tx.phase) ? 'installing' : tx.phase;
      result.progress = tx.message || '';
      result.message = tx.message || '';
    }
    if (busy()) result.canInstallUpstream = false;
    return result;
  }
  function normalise(value) {
    if (!value || value.repository !== UPSTREAM || value.tag !== 'v' + value.version || !/^[0-9a-f]{40}$/.test(value.commit))
      throw new Error('Invalid upstream release');
    release.version(value.version);
    release.validateArtifact(value.artifact, value.tag);
    if (value.artifact.version !== value.version) throw new Error('Upstream version mismatch');
    return { repository: UPSTREAM, version: value.version, tag: value.tag, commit: value.commit,
      artifact: value.artifact, notes: plain(value.notes) };
  }
  function show(value) {
    candidate = value;
    view = Object.assign({}, view, { upstreamVersion: value.version, phase: 'ready', title: 'Home+ Update Available',
      summary: 'Official Home+ ' + value.version + ' is available.', notes: value.notes, message: '', canInstallUpstream: true, progress: '',
      confirmation: hash(JSON.stringify({ currentVersion: options.version, upstream: value })) });
  }
  async function check() {
    if (checking || busy()) return;
    checking = true; view.phase = 'checking'; view.message = 'Checking releases';
    try {
      const value = normalise(await fetchRelease());
      cacheValid = true;
      if (compareVersions(value.version, options.version) <= 0) {
        candidate = null;
        view = Object.assign({}, view, { upstreamVersion: value.version, phase: 'idle', title: 'Home+ Updates', summary: '',
          notes: value.notes, message: 'Home+ is up to date', confirmation: '', canInstallUpstream: false, progress: '' });
      } else show(value);
      save({ lastCheck: now(), nextCheck: now() + DAY, cached: value });
    } catch (e) {
      candidate = null;
      view = Object.assign({}, view, { phase: 'error', title: 'Home+ Update Status', summary: '', notes: '', message: plain(e.message),
        confirmation: '', canInstallUpstream: false, progress: '' });
      save({ nextCheck: now() + RETRY });
    }
    checking = false;
  }
  async function install(body) {
    const confirmed = view.confirmation;
    installing = true; view.phase = 'installing'; view.progress = 'Verifying the confirmed official release';
    try {
      if (options.externalBusy && options.externalBusy()) throw new Error('Another Home+ setup operation is running');
      if (!options.isRoot()) throw new Error('Homebrew Channel root access is needed');
      if (!options.foreground()) throw new Error('Update cancelled because Home+ is no longer in front');
      const fresh = normalise(await fetchRelease());
      show(fresh);
      if (view.confirmation !== confirmed) throw new Error('Release changed. Check and confirm the new package.');
      view.phase = 'installing'; view.progress = 'Preparing a verified backup. Installation continues independently.';
      const launch = options.launchWorker || require('./update-worker').prepare;
      await launch(Object.assign({}, options, { artifact: fresh.artifact, confirmation: confirmed }));
    } catch (e) {
      view.phase = 'error'; view.message = plain(e.message); view.progress = '';
    }
    installing = false;
  }

  try {
    const cached = normalise(prefs().cached);
    cacheValid = true;
    if (compareVersions(cached.version, options.version) > 0) show(cached);
  } catch (e) { /* A notice-only or invalid cache is checked again when enabled. */ }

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
    if (body.action === 'install') {
      if (Object.prototype.hasOwnProperty.call(body, 'target')) throw new Error('Unsupported update target');
      if (busy() || checking) throw new Error('An update transaction is already running');
      if (!candidate || body.version !== candidate.version || body.confirmation !== view.confirmation)
        throw new Error('The exact current release confirmation is required');
      install(body); return state();
    }
    throw new Error('Unknown update action');
  }
  function start() {
    if (timer || closed) return;
    const tick = () => {
      timer = null;
      if (closed) return;
      if (automatic() && (!cacheValid || now() >= (prefs().nextCheck || 0))) check();
      timer = setTimeout(tick, RETRY);
      if (timer.unref) timer.unref();
    };
    timer = setTimeout(tick, options.startupDelay === undefined ? 30000 : options.startupDelay);
    if (timer.unref) timer.unref();
  }
  return { state, act, start, busy, close() { closed = true; clearTimeout(timer); timer = null; } };
}

module.exports = { restoreConfig, createUpdates, compareVersions };
