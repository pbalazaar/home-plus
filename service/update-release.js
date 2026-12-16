/* The latest Home+ in the Homebrew Channel's app list: the release its Update button installs.
 * Asking the list, not GitHub, means a notice never comes before that button works. */
'use strict';
const https = require('https');
const { URL } = require('url');
const { tn, problem } = require('./lang');
const { requestOptions } = require('./net');

const APP = 'com.github.pbalazaar.homeplus';
const LATEST = 'https://repo.webosbrew.org/api/apps/' + APP + '/releases/latest.json';

function version(value) {
  if (typeof value !== 'string' || !/^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/.test(value) ||
      value.split('.').some(n => Number(n) > 999999)) throw new Error(tn('Invalid stable version'));
  return value.split('.').map(Number);
}

function compareVersions(a, b) {
  const x = version(a), y = version(b);
  for (let i = 0; i < 3; i++) if (x[i] !== y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

function plain(value, limit) {
  return String(value || '').replace(/[\x00-\x08\x0b-\x1f\x7f]/g, '').slice(0, limit || 4000);
}

function fetchRelease() {
  return new Promise((resolve, reject) => {
    let settled = false;
    let timer = null;
    const finish = (fn, value) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      fn(value);
    };
    const url = new URL(LATEST);
    const req = https.request(requestOptions(url, { method: 'GET', headers: {
      Accept: 'application/json', 'User-Agent': 'HomePlus-Updater'
    } }), res => {
      if (res.statusCode !== 200) {
        res.resume();
        finish(reject, problem('Release check returned HTTP %d', res.statusCode));
        return;
      }
      const chunks = [];
      let bytes = 0;
      res.on('data', chunk => {
        bytes += chunk.length;
        if (bytes > 1024 * 1024) req.destroy(new Error(tn('Release response exceeds size limit')));
        else chunks.push(chunk);
      });
      res.on('end', () => {
        if (res.complete === false) return finish(reject, new Error(tn('Incomplete release response')));
        try {
          // Home+'s entry: { id, manifest: { id, version, ipkUrl, ... }, ... }. Only its version is used.
          const entry = JSON.parse(Buffer.concat(chunks).toString('utf8'));
          const manifest = entry && entry.manifest;
          if (!entry || entry.id !== APP || !manifest || manifest.id !== APP) throw new Error(tn('No Home+ release in the Homebrew Channel'));
          version(manifest.version);
          finish(resolve, { id: APP, version: manifest.version });
        } catch (e) { finish(reject, e); }
      });
      res.on('error', e => finish(reject, e));
      res.on('close', () => { if (res.complete === false) finish(reject, new Error(tn('Incomplete release response'))); });
    });
    timer = setTimeout(() => req.destroy(new Error(tn('Update request timed out'))), 30000);
    req.on('error', e => finish(reject, e));
    req.on('close', () => clearTimeout(timer));
    req.end();
  });
}

module.exports = { APP, version, compareVersions, plain, fetchRelease };
