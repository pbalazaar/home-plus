/* The wallpaper: one picture of the owner's own, which the Top Shelf shows behind an app that has no artwork
 * (the launcher's PIC_WALL, shelf.c), and the home screen behind the apps below the first row (wallpaper.c). It
 * comes from a phone, through the keys page (keys.js), already cut to the screen's shape and no larger than it: a
 * phone's photo is 12 megapixels or more, which the launcher won't decode, and the service has nothing to shrink
 * one with. Kept beside config.json, so Remove Home+ takes it, and sent nowhere. Design:
 * docs/plans/2026-12-18-wallpaper-design.md. */
'use strict';

const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { problem } = require('./lang');

const MAX_W = 1920, MAX_H = 1080; /* the launcher's screen (home.h: W, H) */
const MAX_BYTES = 4 * 1024 * 1024; /* (one that size at quality 0.9 is a few hundred KB) */
const NAME = 'wallpaper.jpg';

/* A JPEG's size, read from its frame header: one of 8 bits a sample, baseline or progressive, grey or in
 * colour, which is what a canvas makes and what the launcher decodes (stb_image); whole, to its last marker.
 * null for anything else. */
function size(buf) {
  if (!Buffer.isBuffer(buf) || buf.length < 4 || buf[0] !== 0xff || buf[1] !== 0xd8) return null;
  if (buf[buf.length - 2] !== 0xff || buf[buf.length - 1] !== 0xd9) return null; /* (cut short) */
  let i = 2;
  while (i + 4 <= buf.length) {
    if (buf[i] !== 0xff) return null;
    const marker = buf[i + 1];
    if (marker === 0xff) { i++; continue; } /* (fill bytes before a marker) */
    if (marker === 0x01 || (marker >= 0xd0 && marker <= 0xd8)) { i += 2; continue; } /* (markers with nothing after them) */
    if (marker === 0xd9 || marker === 0xda) return null; /* the picture's data, or its end, before any frame header */
    const len = buf.readUInt16BE(i + 2);
    if (len < 2 || i + 2 + len > buf.length) return null;
    if (marker >= 0xc0 && marker <= 0xcf && marker !== 0xc4 && marker !== 0xc8 && marker !== 0xcc) { /* a frame header */
      if (marker > 0xc2 || len < 8 || buf[i + 4] !== 8) return null; /* (lossless, arithmetic-coded, 12-bit) */
      const h = buf.readUInt16BE(i + 5), w = buf.readUInt16BE(i + 7), parts = buf[i + 9];
      return w && h && (parts === 1 || parts === 3) ? { w, h } : null;
    }
    i += 2 + len;
  }
  return null;
}

/* What the phone keeps of a picture w x h: its middle, at the screen's shape, and the size it's sent at, no
 * larger than the screen or than the picture itself. null for one too small to show. The keys page writes this
 * function into its script as it is, so it names nothing from outside itself and uses nothing an old browser lacks. */
function cut(w, h) {
  var W = 1920, H = 1080, MIN_W = 640, MIN_H = 360;
  var wide = w * H > h * W; /* wider than the screen's shape: its height is kept whole */
  var sw = wide ? Math.round(h * W / H) : w, sh = wide ? h : Math.round(w * H / W);
  if (!(sw >= MIN_W && sh >= MIN_H)) return null;
  return { sx: Math.floor((w - sw) / 2), sy: Math.floor((h - sh) / 2), sw: sw, sh: sh, w: Math.min(W, sw), h: Math.min(H, sh) };
}

// dir(): the folder it's kept in. writeFile(path, data, mode): whole or not at all. changed(): one was saved or removed.
module.exports = function createWallpaper({ dir, writeFile, log, changed = () => {} }) {
  let version = null; /* the picture's, '' with none; null until it's looked for */

  const file = () => path.join(dir(), NAME);
  const hash = (buf) => crypto.createHash('sha1').update(buf).digest('hex').slice(0, 16);
  const fits = (buf) => { const s = buf.length <= MAX_BYTES && size(buf); return s && s.w <= MAX_W && s.h <= MAX_H ? s : null; };

  // the file, if it's a wallpaper (it's root's own folder, but nothing else is ever handed to the launcher)
  function load() {
    try {
      const f = file();
      if (fs.statSync(f).size > MAX_BYTES) return null;
      const buf = fs.readFileSync(f);
      return fits(buf) ? buf : null;
    } catch (e) {
      return null;
    }
  }

  function current() {
    if (version === null) {
      const buf = load();
      version = buf ? hash(buf) : '';
    }
    return version;
  }

  // set: there is one. path: where the launcher gets it; a new picture is a new path.
  function status() {
    const v = current();
    return { set: !!v, path: v ? `/wallpaper/${v}` : '' };
  }

  function save(buf) {
    if (!Buffer.isBuffer(buf) || !buf.length) throw problem('No picture arrived');
    if (buf.length > MAX_BYTES) throw problem('The picture is too large');
    const s = size(buf);
    if (!s) throw problem('That isn’t a JPEG picture');
    if (s.w > MAX_W || s.h > MAX_H) throw problem('The picture is too large');
    writeFile(file(), buf, 0o600);
    version = hash(buf);
    log('wallpaper: saved,', `${s.w}x${s.h},`, buf.length, 'bytes');
    changed();
    return status();
  }

  function remove() {
    const had = !!current();
    try { fs.unlinkSync(file()); } catch (e) { if (e.code !== 'ENOENT') throw e; }
    version = '';
    if (had) {
      log('wallpaper: removed');
      changed();
    }
    return status();
  }

  // the picture, asked for by its version: only the one there is now
  function read(v) {
    if (!v || v !== current()) return null;
    const buf = load();
    if (!buf) version = null; /* gone, or changed, under us: looked for again */
    return buf && hash(buf) === v ? buf : null;
  }

  return { status, save, remove, read };
};
module.exports.size = size;
module.exports.cut = cut;
module.exports.MAX_BYTES = MAX_BYTES;
