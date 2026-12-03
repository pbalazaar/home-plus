/* Latest stable release from Home+'s official GitHub repository. */
'use strict';
const https = require('https');
const { URL } = require('url');
const { requestOptions } = require('./net');

const UPSTREAM = 'pbalazaar/home-plus';
const LATEST = 'https://api.github.com/repos/' + UPSTREAM + '/releases/latest';

function version(value) {
  if (typeof value !== 'string' || !/^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/.test(value) ||
      value.split('.').some(n => Number(n) > 999999)) throw new Error('Invalid stable version');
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
    const url = new URL(LATEST);
    const req = https.request(requestOptions(url, { method: 'GET', headers: {
      Accept: 'application/vnd.github+json', 'User-Agent': 'HomePlus-Updater'
    } }), res => {
      if (res.statusCode !== 200) {
        res.resume();
        reject(new Error('Release check returned HTTP ' + res.statusCode));
        return;
      }
      const chunks = [];
      let bytes = 0;
      res.on('data', chunk => {
        bytes += chunk.length;
        if (bytes > 1024 * 1024) req.destroy(new Error('Release response exceeds size limit'));
        else chunks.push(chunk);
      });
      res.on('end', () => {
        if (res.complete === false) return reject(new Error('Incomplete release response'));
        try {
          const release = JSON.parse(Buffer.concat(chunks).toString('utf8'));
          if (!release || release.draft !== false || release.prerelease !== false ||
              typeof release.tag_name !== 'string' || release.tag_name[0] !== 'v') throw new Error('No stable upstream release');
          const v = release.tag_name.slice(1);
          version(v);
          resolve({ repository: UPSTREAM, version: v, tag: release.tag_name, notes: plain(release.body) });
        } catch (e) { reject(e); }
      });
      res.on('error', reject);
      res.on('close', () => { if (res.complete === false) reject(new Error('Incomplete release response')); });
    });
    const timer = setTimeout(() => req.destroy(new Error('Update request timed out')), 30000);
    req.on('error', e => { clearTimeout(timer); reject(e); });
    req.on('close', () => clearTimeout(timer));
    req.end();
  });
}

module.exports = { UPSTREAM, version, compareVersions, plain, fetchRelease };
