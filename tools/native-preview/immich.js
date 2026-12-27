/* A stand-in for an Immich server (immich.app): what its own page for a share link asks, answered as 2.7.5 and 4.0.1 did.
 * For the preview (harness.js) and test/immich.test.js.
 * album: { key, slug, name, photos: [{ id, month, ratio, video, jpeg }] }, read at each request; month is a day such as
 * "2026-12-01", and jpeg the preview sent for it. The key "locked" is a link with a password, "single" one to photos. */
'use strict';

const ID = '11111111-2222-3333-4444-555555555555';
const no = (status, message) => ({ status, json: { message, error: 'Unauthorized', statusCode: status } });

module.exports = (album) => (url) => {
  const p = url.pathname, q = url.searchParams, key = q.get('key'), slug = q.get('slug');
  const ours = key ? key === album.key : !!slug && slug === album.slug;
  if (!p.startsWith('/api/')) return no(404, `Cannot GET ${p}`);
  if (p === '/api/shared-links/me') {
    if (key === 'locked') return no(401, 'Password required');
    if (key === 'single') return { json: { id: 'l2', type: 'INDIVIDUAL', assets: [{ id: 'a' }] } };
    if (!ours) return no(401, slug ? 'Invalid share slug' : 'Invalid share key');
    return { json: { id: 'l1', type: 'ALBUM', assets: [], album: { id: ID, albumName: album.name, assetCount: album.photos.length } } };
  }
  if (!ours) return no(401, 'Invalid share key');
  if (p === '/api/timeline/buckets' && q.get('albumId') === ID) {
    const months = [...new Set(album.photos.map((f) => f.month))];
    return { json: months.map((m) => ({ timeBucket: m, count: album.photos.filter((f) => f.month === m).length })) };
  }
  if (p === '/api/timeline/bucket' && q.get('albumId') === ID) {
    const some = album.photos.filter((f) => f.month === q.get('timeBucket'));
    return { json: { id: some.map((f) => f.id), isImage: some.map((f) => !f.video), ratio: some.map((f) => f.ratio) } };
  }
  const asked = /^\/api\/assets\/([\w-]+)\/thumbnail$/.exec(p);
  const photo = asked && q.get('size') === 'preview' && album.photos.find((f) => f.id === asked[1]);
  return photo ? { type: 'image/jpeg', body: photo.jpeg } : no(400, 'Not found or no asset.view access');
};
