'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const https = require('https');
const http = require('http');
const { URL } = require('url');
const release = require('../service/update-release');
const { mockServer } = require('./helpers');
test('official release reader validates exact manifest, package identity and commit without downloading the package', async () => {
  const version = '0.27.0';
  const tag = 'v' + version;
  const manifestName = release.APP + '.manifest.json';
  const ipkName = release.APP + '_' + version + '_all.ipk';
  const prefix = '/' + release.UPSTREAM + '/releases/download/' + tag + '/';
  const asset = (name, size) => ({
    name, size,
    browser_download_url: 'https://github.com' + prefix + name
  });
  const latest = {
    draft: false,
    prerelease: false,
    tag_name: tag,
    body: 'Release notes',
    assets: [asset(manifestName, 200), asset(ipkName, 100)]
  };
  const manifest = {
    id: release.APP,
    version,
    ipkUrl: ipkName,
    ipkSize: 100,
    ipkHash: { sha256: 'b'.repeat(64) }
  };
  const fork = 'MoBluey/home-plus';
  const customTag = 'upstream-v' + version;
  const resultName = release.APP + '.update.json';
  const resultURL = 'https://github.com/' + fork + '/releases/download/' + customTag + '/' + resultName;
  const custom = { draft: false, prerelease: false, tag_name: customTag,
    assets: [{ name: resultName, browser_download_url: resultURL }] };
  const result = { schemaVersion: 1, status: 'conflict' };
  let mode = 'normal';
  const server = await mockServer((req, url) => {
    if (mode === 'http') return { status: 403, json: {} };
    if (url.pathname === '/repos/' + fork + '/releases/tags/' + customTag) return { json: custom };
    if (url.pathname === '/' + fork + '/releases/download/' + customTag + '/' + resultName) return { json: result };
    if (url.pathname === '/repos/' + release.UPSTREAM + '/releases/latest') return { json: latest };
    if (url.pathname === prefix + manifestName) return { json: manifest };
    if (url.pathname === '/repos/' + release.UPSTREAM + '/git/ref/tags/' + tag) {
      if (mode === 'tag') return { json: { object: { type: 'tag', sha256: undefined, sha: 'c'.repeat(40) } } };
      if (mode === 'bad-ref') return { json: { object: { type: 'tag', sha: '../../Other/fork' } } };
      return { json: { object: { type: 'commit', sha: 'a'.repeat(40) } } };
    }
    if (url.pathname === '/repos/' + release.UPSTREAM + '/git/tags/' + 'c'.repeat(40))
      return { json: { object: { type: 'commit', sha: 'a'.repeat(40) } } };
  });
  const original = https.request;
  const base = new URL(server.base);
  https.request = (options, callback) => http.request(Object.assign({}, options, {
    protocol: 'http:', hostname: '127.0.0.1', port: base.port
  }), callback);
  try {
    const value = await release.fetchRelease();
    assert.deepStrictEqual(value, {
      repository: release.UPSTREAM,
      version,
      tag,
      commit: 'a'.repeat(40),
      artifact: {
        url: 'https://github.com' + prefix + ipkName,
        size: 100,
        sha256: 'b'.repeat(64),
        version
      },
      notes: 'Release notes'
    });
    assert.strictEqual(server.hits.length, 3);
    assert(server.hits.every(hit => !hit.path.endsWith('.ipk')));
    assert(server.hits.every(hit => hit.path.indexOf('Other/fork') === -1));

    const managed = await release.fetchRelease(fork);
    assert.deepStrictEqual(managed.upstream, value);
    assert.deepStrictEqual(managed.result, result);
    assert.strictEqual(managed.resultMessage, '');

    mode = 'tag';
    assert.strictEqual((await release.fetchRelease()).commit, 'a'.repeat(40));
    mode = 'bad-ref';
    await assert.rejects(release.fetchRelease(), /tag object/i);
    assert(server.hits.every(hit => hit.path.indexOf('Other/fork') === -1));
    mode = 'http';
    await assert.rejects(release.fetchRelease(), /HTTP 403/);
  } finally {
    https.request = original;
    await server.close();
  }
});
test('official package URLs, sizes, hashes and stable versions are strict', () => {
  assert(release.compareVersions('0.9.0', '0.10.0') < 0);
  for (const value of ['1.0', '1.0.0-beta', '01.0.0', '1.0.1000000'])
    assert.throws(() => release.version(value));

  const artifact = {
    version: '1.2.3',
    size: 3,
    sha256: 'b'.repeat(64),
    url: 'https://github.com/' + release.UPSTREAM + '/releases/download/v1.2.3/' +
      release.APP + '_1.2.3_all.ipk'
  };
  assert.strictEqual(release.validateArtifact(artifact, 'v1.2.3'), artifact);
  for (const change of [
    { url: artifact.url.replace(release.UPSTREAM, 'Other/fork') },
    { url: artifact.url + '?x=1' },
    { url: artifact.url.replace(release.APP, 'another.app') },
    { sha256: 'bad' },
    { size: 0 },
    { size: release.MAX_IPK + 1 }
  ]) assert.throws(() => release.validateArtifact(Object.assign({}, artifact, change), 'v1.2.3'));
});
test('download rejects untrusted redirects before contacting another host', async () => {
  const server = await mockServer(() => ({ status: 302, headers: { Location: 'https://evil.example/package.ipk' } }));
  const original = https.request;
  const base = new URL(server.base);
  https.request = (options, callback) => http.request(Object.assign({}, options, {
    protocol: 'http:', hostname: '127.0.0.1', port: base.port
  }), callback);
  try {
    await assert.rejects(release.download('https://github.com/' + release.UPSTREAM, 1024), /Untrusted/);
    assert.strictEqual(server.hits.length, 1);
  } finally {
    https.request = original;
    await server.close();
  }
});
