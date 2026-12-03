/* Confirmed updates: checking never downloads a package or changes installation. */
'use strict';
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const release = require('./update-release');
const { RUNTIME_COOKIE } = require('./update-archive');
const { compareVersions, validateArtifact, plain, UPSTREAM, repository, forkRepository } = release;

const DAY = 24 * 60 * 60 * 1000;
const RETRY = 60 * 60 * 1000;
const hash = value => crypto.createHash('sha256').update(value).digest('hex');

function provenance(appDir, serviceDir, packageDir) {
  try {
    const info = JSON.parse(fs.readFileSync(path.join(appDir, 'update-info.json'), 'utf8'));
    if (info.schemaVersion !== 1 || !info.upstream || info.upstream.repository !== UPSTREAM || !info.source || !repository(info.source.repository) ||
        !/^[0-9a-f]{40}$/.test(info.source.commit) || !/^[0-9a-f]{40}$/.test(info.source.base) || !/^[0-9a-f]{40}$/.test(info.upstream.commit) ||
        !info.fileHashes || !Object.keys(info.fileHashes).length || typeof info.customised !== 'boolean' || !Array.isArray(info.customisations))
      throw new Error('Unknown build provenance');
    if (info.source.bases !== undefined && (!Array.isArray(info.source.bases) || !info.source.bases.length ||
        info.source.bases.some(value => !/^[0-9a-f]{40}$/.test(value)) ||
        info.source.bases.some((value, index) => index && value <= info.source.bases[index - 1])))
      throw new Error('Unknown integration bases');
    release.version(info.upstream.version);
    const seen = {};
    function walk(dir, prefix, runtimeExclusions) {
      for (const name of fs.readdirSync(dir)) {
        if (runtimeExclusions && (name === 'update-info.json' || name === 'api-token' || name === 'cache' || name === 'data')) continue;
        const file = path.join(dir, name), key = prefix + '/' + name, stat = fs.lstatSync(file);
        if (key === 'application/' + RUNTIME_COOKIE) {
          if (!stat.isFile()) throw new Error('Unverified runtime file');
          continue;
        }
        if (prefix === 'application' && /^qml-[a-z0-9]+$/.test(name) && stat.isSymbolicLink() && fs.readlinkSync(file) === 'qml') continue;
        if (stat.isDirectory()) walk(file, key, runtimeExclusions);
        else if (!stat.isFile() || info.fileHashes[key] !== hash(fs.readFileSync(file))) throw new Error('Installed files have unverified changes');
        else seen[key] = true;
      }
    }
    walk(appDir, 'application', true); walk(serviceDir, 'service', true); walk(packageDir, 'package', false);
    if (Object.keys(info.fileHashes).some(key => key !== 'application/' + RUNTIME_COOKIE && !seen[key]))
      throw new Error('Installed file inventory is incomplete');
    return { known: true, info, label: info.customised ? 'Custom build' : 'Official build' };
  } catch (error) {
    return { known: false, label: 'Unknown build', warning: 'Installed copy unverified. Replacement drops custom code.' };
  }
}

// Called only by the live service, synchronously with its other config writers.
// The detached installer never replaces config.json, including during recovery.
function restoreConfig(state, writeConfig, suspendDefault) {
  const saved = JSON.parse(fs.readFileSync(state.configBackup, 'utf8'));
  if (!saved || typeof saved !== 'object' || Array.isArray(saved)) throw new Error('Recovery config snapshot is unusable');
  let config;
  try { config = JSON.parse(fs.readFileSync(state.configPath, 'utf8')); }
  catch (error) { if (error.code !== 'ENOENT' && !(error instanceof SyntaxError)) throw error; }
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
  let current = provenance(options.appDir, options.serviceDir || __dirname, options.packageDir);
  let feed = current.known && forkRepository(current.info.source.repository) ? current.info.source.repository : null;
  let candidate = null, checking = false, installing = false, timer = null, closed = false, cacheValid = false;
  let view = { returnValue: true, currentVersion: options.version, upstreamVersion: '', phase: 'idle', currentSource: current.label,
    automatic: false, prompt: false, ignoredVersion: '', confirmation: '', title: 'Home+ Updates', summary: '', notes: '',
    warning: current.warning || '', message: '', canInstallPreserved: false, canInstallUpstream: false, progress: '' };

  function refreshProvenance() {
    current = provenance(options.appDir, options.serviceDir || __dirname, options.packageDir);
    feed = current.known && forkRepository(current.info.source.repository) ? current.info.source.repository : null;
    view.currentSource = current.label;
    view.warning = current.warning || '';
  }
  function prefs() { return options.readConfig().updates || {}; }
  function save(values) {
    const config = options.readConfig();
    config.updates = Object.assign({}, config.updates, values);
    options.writeConfig(config);
  }
  function automatic() { return prefs().automatic === true; }
  function ignored(p) {
    const value = p.ignoredVersion;
    try { release.version(value); return value; } catch (error) { return ''; }
  }
  function transaction() {
    try {
      const value = JSON.parse(fs.readFileSync(path.join(options.stateDir, 'transaction.json'), 'utf8'));
      if (value.schemaVersion !== 1 || typeof value.active !== 'boolean') throw new Error('Invalid recovery state');
      return value;
    } catch (error) {
      return error.code === 'ENOENT' ? null : { active: true, phase: 'recovering', message: 'Update recovery state is unreadable. The previous backup has been retained.' };
    }
  }
  function busy() { const value = transaction(); return installing || !!(value && value.active); }
  function state() {
    const p = prefs(), ignoredVersion = ignored(p), tx = transaction();
    const result = Object.assign({}, view, { automatic: p.automatic === true, ignoredVersion,
      prompt: !!candidate && !checking && !busy() && p.automatic === true &&
        (!ignoredVersion || compareVersions(candidate.upstream.version, ignoredVersion) > 0) });
    if (tx && (tx.active || view.phase === 'installing' || !candidate)) {
      result.phase = tx.phase === 'uncertain' ? 'recovering' : ['prepared', 'verifying', 'awaiting-entry', 'restoring-home'].includes(tx.phase) ? 'installing' : tx.phase;
      result.progress = tx.message || '';
      result.message = tx.message || '';
    }
    if (busy()) { result.canInstallPreserved = false; result.canInstallUpstream = false; }
    return result;
  }
  function integrationBases(source) {
    if (source.bases === undefined) return;
    if (!Array.isArray(source.bases) || !source.bases.length || source.bases.some(value => !/^[0-9a-f]{40}$/.test(value)) ||
        source.bases.some((value, index) => index && value <= source.bases[index - 1]))
      throw new Error('Custom build result has invalid integration bases');
  }
  function normalise(raw) {
    const data = raw && raw.upstream ? raw : { upstream: raw, result: null, resultMessage: '' };
    const upstream = data && data.upstream;
    if (!upstream || upstream.repository !== UPSTREAM || upstream.tag !== 'v' + upstream.version || !/^[0-9a-f]{40}$/.test(upstream.commit))
      throw new Error('Invalid upstream release');
    release.version(upstream.version);
    validateArtifact(upstream.artifact, UPSTREAM, upstream.tag);
    if (upstream.artifact.version !== upstream.version) throw new Error('Upstream version mismatch');
    const result = feed ? data.result : null;
    if (result && (result.schemaVersion !== 1 || !result.upstream || result.upstream.repository !== UPSTREAM ||
        result.upstream.version !== upstream.version || result.upstream.tag !== upstream.tag || result.upstream.commit !== upstream.commit ||
        !result.source || result.source.repository !== feed || !/^[0-9a-f]{40}$/.test(result.source.commit) ||
        !/^[0-9a-f]{40}$/.test(result.source.base) || !['ready', 'conflict', 'failed'].includes(result.status) ||
        !Array.isArray(result.customisations) || !Array.isArray(result.conflicts)))
      throw new Error('Custom build result does not match the upstream release');
    if (result) integrationBases(result.source);
    let preserved = current.known && current.info.source.repository === UPSTREAM && !current.info.customised ? upstream.artifact : null;
    if (result && result.status === 'ready') {
      if (result.artifact) {
        if (result.artifact.version !== upstream.version) throw new Error('Custom package version mismatch');
        validateArtifact(result.artifact, feed, 'upstream-v' + upstream.version, result.source.commit);
        preserved = result.artifact;
      } else if (!result.customisations.length) preserved = upstream.artifact;
      else throw new Error('Custom build package is missing');
    }
    if (!current.known) preserved = null;
    return { upstream, result: result || null, preserved, resultMessage: plain(data.resultMessage) };
  }
  function show(value) {
    candidate = value;
    const result = value.result;
    view = Object.assign({}, view, { upstreamVersion: value.upstream.version,
      phase: value.preserved ? 'ready' : result && result.status !== 'ready' ? result.status : 'ready',
      title: result && result.status !== 'ready' ? 'Custom build could not be prepared' : 'Home+ Update Available',
      summary: value.preserved === value.upstream.artifact ? 'Official Home+ ' + value.upstream.version + ' is available.' :
        value.preserved ? 'Custom changes are preserved. Upstream ' + value.upstream.version + ' is available.' :
          'Official upstream ' + value.upstream.version + ' is available.',
      notes: plain(value.upstream.notes), message: result ? plain(result.message) : plain(value.resultMessage),
      warning: !current.known || current.info.customised ? (current.warning ? current.warning + ' ' : '') + 'Install upstream drops custom code.' : '',
      canInstallPreserved: !!value.preserved, canInstallUpstream: value.preserved !== value.upstream.artifact, progress: '',
      confirmation: hash(JSON.stringify({ installed: current, upstream: value.upstream, preserved: value.preserved, result: value.result })) });
  }
  async function check() {
    if (checking || busy()) return;
    checking = true; view.phase = 'checking'; view.message = 'Checking releases';
    try {
      refreshProvenance();
      const value = normalise(await fetchRelease(feed));
      cacheValid = true;
      if (compareVersions(value.upstream.version, options.version) <= 0) {
        candidate = null;
        view = Object.assign({}, view, { upstreamVersion: value.upstream.version, phase: 'idle', title: 'Home+ Updates', summary: '',
          notes: value.upstream.notes, message: 'Home+ is up to date', confirmation: '', canInstallPreserved: false,
          canInstallUpstream: false, progress: '' });
      } else show(value);
      save({ lastCheck: now(), nextCheck: now() + DAY, cached: value });
    } catch (error) {
      candidate = null;
      view = Object.assign({}, view, { phase: 'error', title: 'Home+ Update Status', summary: '', notes: '', message: plain(error.message),
        confirmation: '', canInstallPreserved: false, canInstallUpstream: false, progress: '' });
      save({ nextCheck: now() + RETRY });
    }
    checking = false;
  }
  async function install(body) {
    const confirmed = view.confirmation;
    installing = true; view.phase = 'installing'; view.progress = 'Verifying the confirmed release';
    try {
      if (options.externalBusy && options.externalBusy()) throw new Error('Another Home+ setup operation is running');
      if (!options.isRoot()) throw new Error('Homebrew Channel root access is needed');
      if (!options.foreground()) throw new Error('Update cancelled because Home+ is no longer in front');
      refreshProvenance();
      const fresh = normalise(await fetchRelease(feed)); show(fresh);
      if (view.confirmation !== confirmed) throw new Error('Release changed. Check and confirm the new package.');
      const artifact = body.target === 'preserve' ? fresh.preserved : fresh.upstream.artifact;
      if (!artifact) throw new Error('The confirmed package is no longer available');
      view.phase = 'installing'; view.progress = 'Preparing a verified backup. Installation continues independently.';
      const launch = options.launchWorker || require('./update-worker').prepare;
      await launch(Object.assign({}, options, { artifact, confirmation: confirmed, target: body.target }));
    } catch (error) {
      view.phase = 'error'; view.message = plain(error.message); view.progress = '';
    }
    installing = false;
  }

  try {
    const cached = prefs().cached;
    if (cached) {
      const value = normalise(cached);
      cacheValid = true;
      if (compareVersions(value.upstream.version, options.version) > 0) show(value);
    }
  } catch (error) { /* A notice-only or invalid cache is checked again when enabled. */ }

  async function act(body) {
    if (!body || typeof body !== 'object') throw new Error('Invalid update action');
    if (body.action === 'automatic') {
      if (typeof body.enabled !== 'boolean') throw new Error('Invalid automatic preference');
      save({ automatic: body.enabled, nextCheck: body.enabled ? 0 : prefs().nextCheck });
      return state();
    }
    if (body.action === 'check') { check(); return state(); }
    if (body.action === 'keep') {
      if (!candidate || body.version !== candidate.upstream.version) throw new Error('The current release has changed');
      const ignoredVersion = ignored(prefs());
      if (!ignoredVersion || compareVersions(body.version, ignoredVersion) > 0) save({ ignoredVersion: body.version });
      return state();
    }
    if (body.action === 'install') {
      if (busy() || checking) throw new Error('An update transaction is already running');
      if (!candidate || body.version !== candidate.upstream.version || body.confirmation !== view.confirmation ||
          !['preserve', 'upstream'].includes(body.target) || (body.target === 'preserve' && !candidate.preserved))
        throw new Error('The exact current release confirmation and target are required');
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

module.exports = { restoreConfig, createUpdates, compareVersions, validateArtifact, provenance };
