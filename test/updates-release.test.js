'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const https = require('https');
const http = require('http');
const { URL } = require('url');
const release = require('../service/update-release');
const { mockServer } = require('./helpers');

test('official release check makes one metadata request and never requests packages or forks', async () => {
  let mode = 'ready';
  const server = await mockServer((req, url) => {
    if (mode === 'http') return { status: 403, json: {} };
    if (url.pathname === '/repos/pbalazaar/home-plus/releases/latest') return { json: {
      draft: false, prerelease: false, tag_name: mode === 'invalid' ? 'v1.2.3-beta' : 'v1.2.3', body: 'Release notes'
    } };
  });
  const original = https.request, base = new URL(server.base);
  https.request = (options, callback) => http.request(Object.assign({}, options, {
    protocol: 'http:', hostname: '127.0.0.1', port: base.port
  }), callback);
  try {
    assert.deepStrictEqual(await release.fetchRelease(), {
      repository: 'pbalazaar/home-plus', version: '1.2.3', tag: 'v1.2.3', notes: 'Release notes'
    });
    assert.strictEqual(server.hits.length, 1);
    assert.strictEqual(server.hits[0].path, '/repos/pbalazaar/home-plus/releases/latest');
    assert(!server.hits.some(hit => /\.ipk|MoBluey|releases\/download/.test(hit.path)));
    mode = 'invalid'; await assert.rejects(release.fetchRelease(), /version/);
    mode = 'http'; await assert.rejects(release.fetchRelease(), /HTTP 403/);
  } finally { https.request = original; await server.close(); }
});

test('versions are strict numeric stable releases', () => {
  assert(release.compareVersions('0.9.0', '0.10.0') < 0);
  for (const value of ['1.0', '1.0.0-beta', '01.0.0', '1.0.1000000']) assert.throws(() => release.version(value));
});
