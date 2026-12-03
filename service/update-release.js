/* Fixed upstream and a packaged-provenance-bound fork; never request-supplied feeds. */
'use strict';
const https = require('https');
const { URL } = require('url');
const { requestOptions } = require('./net');

const APP = 'com.github.pbalazaar.homeplus';
const UPSTREAM = 'pbalazaar/home-plus';
const repository = value => typeof value === 'string' && /^[A-Za-z0-9](?:[A-Za-z0-9-]{0,37}[A-Za-z0-9])?\/[A-Za-z0-9_.-]{1,100}$/.test(value) &&
  !value.includes('..') && !/\.git$/i.test(value) && value.split('/')[1] !== '.';
const forkRepository = value => repository(value) && value.toLowerCase() !== UPSTREAM;
const MAX_IPK = 128 * 1024 * 1024;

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
function validURL(value, redirects) {
  const url = new URL(value);
  const hosts = ['api.github.com', 'github.com'].concat(redirects ? ['release-assets.githubusercontent.com', 'objects.githubusercontent.com'] : []);
  if (url.protocol !== 'https:' || url.username || url.password || url.port || url.hash || !hosts.includes(url.hostname)) throw new Error('Untrusted update URL');
  return url;
}
function validateArtifact(artifact, repositoryOrTag, requestedTag, sourceCommit) {
  const repo = requestedTag === undefined ? UPSTREAM : repositoryOrTag;
  const tag = requestedTag === undefined ? repositoryOrTag : requestedTag;
  if (!artifact || !repository(repo) || (repo !== UPSTREAM && !forkRepository(repo))) throw new Error('Invalid update artifact');
  version(artifact.version);
  if (tag !== (repo === UPSTREAM ? 'v' : 'upstream-v') + artifact.version) throw new Error('Invalid update artifact tag');
  const suffix = repo === UPSTREAM ? '' : '_' + String(sourceCommit || '').slice(0, 12) + '_' + String(artifact.sha256 || '').slice(0, 12);
  if (repo !== UPSTREAM && !/^[0-9a-f]{40}$/.test(sourceCommit)) throw new Error('Missing custom build source revision');
  const expected = '/' + repo + '/releases/download/' + tag + '/' + APP + '_' + artifact.version + suffix + '_all.ipk';
  const url = validURL(artifact.url, false);
  if (url.hostname !== 'github.com' || artifact.url !== 'https://github.com' + expected || url.pathname !== expected || url.search ||
      !/^[0-9a-f]{64}$/.test(artifact.sha256) || !Number.isInteger(artifact.size) || artifact.size < 1 || artifact.size > MAX_IPK)
    throw new Error('Invalid update artifact identity, size or hash');
  return artifact;
}
function download(address, limit) {
  const deadline = Date.now() + 30000;
  function step(value, remaining) {
    return new Promise((resolve, reject) => {
      let url;
      try { url = validURL(value, true); } catch (e) { reject(e); return; }
      const req = https.request(requestOptions(url, { method: 'GET', headers: {
        Accept: 'application/vnd.github+json', 'User-Agent': 'HomePlus-Updater'
      } }), res => {
        if ([301, 302, 303, 307, 308].includes(res.statusCode)) {
          res.resume(); clearTimeout(timer);
          if (!remaining || !res.headers.location) return reject(new Error('Too many update redirects'));
          return step(new URL(res.headers.location, url).href, remaining - 1).then(resolve, reject);
        }
        if (res.statusCode !== 200) { res.resume(); clearTimeout(timer); return reject(new Error('Release check returned HTTP ' + res.statusCode)); }
        const chunks = []; let bytes = 0;
        res.on('data', chunk => {
          bytes += chunk.length;
          if (bytes > limit) req.destroy(new Error('Update download exceeds size limit'));
          else chunks.push(chunk);
        });
        res.on('end', () => {
          clearTimeout(timer);
          if (res.complete === false) return reject(new Error('Incomplete update download'));
          resolve(Buffer.concat(chunks));
        });
        res.on('error', reject);
        res.on('close', () => { if (res.complete === false) reject(new Error('Incomplete update download')); });
      });
      const timer = setTimeout(() => req.destroy(new Error('Update request timed out')), Math.max(1, deadline - Date.now()));
      req.on('error', e => { clearTimeout(timer); reject(e); });
      req.end();
    });
  }
  return step(address, 4);
}
const json = async url => JSON.parse((await download(url, 1024 * 1024)).toString('utf8'));
function asset(release, name, repo = UPSTREAM) {
  const matches = (release.assets || []).filter(item => item.name === name);
  const expected = 'https://github.com/' + repo + '/releases/download/' + release.tag_name + '/' + name;
  if (matches.length !== 1 || matches[0].browser_download_url !== expected) throw new Error('Release asset is missing or ambiguous');
  return matches[0];
}
async function fetchRelease(fork) {
  if (fork !== null && fork !== undefined && !forkRepository(fork)) throw new Error('Invalid managed fork repository');
  const value = await json('https://api.github.com/repos/' + UPSTREAM + '/releases/latest');
  if (!value || value.draft !== false || value.prerelease !== false || typeof value.tag_name !== 'string' || value.tag_name[0] !== 'v')
    throw new Error('No stable upstream release');
  const v = value.tag_name.slice(1); version(v);
  const manifestName = APP + '.manifest.json';
  const manifest = await json(asset(value, manifestName).browser_download_url);
  if (manifest.id !== APP || manifest.version !== v || manifest.ipkUrl !== APP + '_' + v + '_all.ipk') throw new Error('Upstream manifest identity mismatch');
  const ipk = asset(value, manifest.ipkUrl);
  const artifact = validateArtifact({ url: ipk.browser_download_url, size: manifest.ipkSize,
    sha256: manifest.ipkHash && manifest.ipkHash.sha256, version: v }, value.tag_name);
  if (ipk.size !== artifact.size) throw new Error('Upstream asset size mismatch');
  let ref = await json('https://api.github.com/repos/' + UPSTREAM + '/git/ref/tags/' + value.tag_name);
  for (let i = 0; ref.object && ref.object.type === 'tag' && i < 3; i++) {
    if (!/^[0-9a-f]{40}$/.test(ref.object.sha)) throw new Error('Invalid release tag object');
    ref = await json('https://api.github.com/repos/' + UPSTREAM + '/git/tags/' + ref.object.sha);
  }
  if (!ref.object || ref.object.type !== 'commit' || !/^[0-9a-f]{40}$/.test(ref.object.sha)) throw new Error('Cannot resolve release commit');
  const upstream = { repository: UPSTREAM, version: v, tag: value.tag_name, commit: ref.object.sha, artifact, notes: plain(value.body) };
  // Preserve the official-only flat contract for existing callers.
  if (!fork) return upstream;
  let result = null, resultMessage = '';
  try {
    const custom = await json('https://api.github.com/repos/' + fork + '/releases/tags/upstream-v' + v);
    if (custom.draft !== false || custom.prerelease !== false || custom.tag_name !== 'upstream-v' + v) throw new Error('Custom build is not published');
    result = await json(asset(custom, APP + '.update.json', fork).browser_download_url);
  } catch (error) { resultMessage = 'Custom build result is unavailable. ' + plain(error.message, 200); }
  return { upstream, result, resultMessage };
}

module.exports = { APP, UPSTREAM, repository, forkRepository, MAX_IPK, version, compareVersions, plain, validURL, validateArtifact, download, fetchRelease };
