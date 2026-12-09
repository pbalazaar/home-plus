/* Home+'s texts in another language. The English text is the key: tr('Home Button') gives that text in the
 * language in use, or the English itself where the language has none. A language is one file in the app's
 * assets/locales, <tag>.json: {"name", "status", "strings": {English: translation}}; the launcher reads the
 * same files (native/src/lang.c). Design: docs/plans/2026-12-09-ui-languages-design.md.
 * A language's file is somebody else's text and is read as such: no file over MAX_FILE, and no entry that's
 * empty, over MAX_TEXT, or whose placeholders aren't its English's, since the launcher's are printf formats.
 * That rule is written here and in lang.c, and test/fixtures/placeholders.json holds both to it. */
'use strict';

const fs = require('fs');
const path = require('path');

const MAX_FILE = 512 * 1024;
const MAX_TEXT = 2000; /* bytes */
const MAX_SPECS = 8;
const TAG = /^[A-Za-z]{2}(?:[A-Za-z0-9-]{0,12}[A-Za-z0-9])?$/; /* "de", "pt-BR", "zh-Hans": a file's name, and no path */
/* One conversion: a number ("%2$s") or none, what stands before the conversion, kept as written, and it. */
const SPEC = /%(?:(\d+)\$)?([-+ #0-9.hlzjtL]{0,10})([diouxXeEfgGcs])/y;
const FILL = /%%|%(?:(\d+)\$)?[sd]/g;

let strings = null; /* English -> the text in the language in use; null: English */
let tag = 'en';

/* A format's conversions, in order; null if it has a "%" that starts none ("%%" is a percent sign), or
 * more of them than any text of Home+'s. */
function specs(text) {
  const list = [];
  for (let i = text.indexOf('%'); i >= 0; i = text.indexOf('%', i)) {
    if (text[i + 1] === '%') { i += 2; continue; }
    SPEC.lastIndex = i;
    const m = SPEC.exec(text);
    if (!m || list.length === MAX_SPECS) return null;
    list.push({ numbered: m[1] !== undefined, num: m[1] === undefined ? 0 : Math.min(parseInt(m[1], 10), MAX_SPECS + 1), spec: m[2] + m[3] });
    i += m[0].length;
  }
  return list;
}

/* True if a translation may stand in for its English as a printf format: the same conversions in the same
 * order, or every one numbered ("%2$s") with each number used. */
function sameFormat(english, translation) {
  if (typeof english !== 'string' || typeof translation !== 'string') return false;
  const a = specs(english), b = specs(translation);
  if (!a || !b || a.some((s) => s.numbered)) return false;
  const numbered = b.filter((s) => s.numbered).length;
  if (!numbered) return a.length === b.length && a.every((s, i) => s.spec === b[i].spec);
  if (numbered !== b.length) return false; /* printf takes them all numbered, or none */
  const used = a.map(() => false);
  for (const s of b) {
    if (s.num < 1 || s.num > a.length || s.spec !== a[s.num - 1].spec) return false;
    used[s.num - 1] = true;
  }
  return used.every(Boolean); /* printf can't step over an argument nobody names */
}

/* Reads a language's file: { tag, name, status, strings, dropped }. strings holds the entries that can be
 * used and dropped the others, each with why. Throws for a file that can't be used at all. */
function read(file) {
  const name = path.basename(file, '.json');
  if (!TAG.test(name)) throw new Error(`${name} isn't a language's tag`);
  if (fs.statSync(file).size > MAX_FILE) throw new Error(`${name}.json is over ${MAX_FILE} bytes`);
  const data = JSON.parse(fs.readFileSync(file, 'utf8'));
  const object = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
  if (!object(data) || !object(data.strings)) throw new Error(`${name}.json has no "strings"`);
  const taken = Object.create(null), dropped = [];
  for (const english of Object.keys(data.strings)) {
    const text = data.strings[english];
    const why = !english ? 'no English text' : typeof text !== 'string' ? 'not a text' : !text ? 'empty'
      : Buffer.byteLength(text) > MAX_TEXT ? `over ${MAX_TEXT} bytes`
        : !sameFormat(english, text) ? 'its placeholders aren\'t the English text\'s' : '';
    if (why) dropped.push({ english, why });
    else taken[english] = text;
  }
  return {
    tag: name,
    name: typeof data.name === 'string' && data.name ? data.name : name,
    status: data.status === 'checked' ? 'checked' : 'draft', /* (a draft is never used unasked: the safe reading) */
    strings: taken,
    dropped
  };
}

/* Uses a language: its tag, with the folder its file is in; nothing, or "en", for English. False if its
 * file can't be used, and then it's English. */
function use(wanted, dir) {
  strings = null;
  tag = 'en';
  if (!wanted || wanted === 'en') return true;
  if (typeof wanted !== 'string' || !TAG.test(wanted)) return false;
  let language;
  try { language = read(path.join(dir, `${wanted}.json`)); } catch (e) { return false; }
  strings = language.strings;
  tag = language.tag;
  return true;
}

/* The text in the language in use, else the one given; with more arguments, they fill its placeholders
 * ("%s", "%d", or numbered, "%2$s"). */
function tr(english, ...args) {
  const text = strings && typeof english === 'string' && strings[english] !== undefined ? strings[english] : english;
  return !args.length || typeof text !== 'string' ? text : fill(text, args);
}

function fill(text, args) {
  let next = 0;
  return text.replace(FILL, (m, num) => (m === '%%' ? '%' : String(args[num ? num - 1 : next++])));
}

/* Marks a text kept in a table; it's looked up when it's sent to be shown: tr(e.title). */
const tn = (english) => english;

/* An error to throw for something the screen will say: its message is English, for the log, and shown()
 * gives it in the language in use. throw problem('%s can’t be deleted', title) */
function problem(english, ...args) {
  const e = new Error(args.length ? fill(english, args) : english);
  e.english = english;
  e.args = args;
  return e;
}

/* What the screen says of an error: a problem()'s text in the language in use; any other error's message,
 * looked up as it is (one thrown with tn('...') has a translation, a reason webOS gave has none). */
function shown(e) {
  if (e && typeof e.english === 'string') return tr.apply(null, [e.english].concat(e.args || []));
  return tr(e && e.message);
}

/* The source text of a call's first argument: from just past its "(" to the "," or ")" that ends it,
 * without what's inside brackets of its own, so the key in tr(names['key']) isn't taken for a text. */
function firstArgument(source, from) {
  let depth = 0, out = '';
  for (let i = from; i < source.length; i++) {
    const c = source[i];
    if (c === '"' || c === '\'' || c === '`') {
      const start = i;
      for (i++; i < source.length && source[i] !== c; i++) if (source[i] === '\\') i++;
      if (!depth) out += source.slice(start, i + 1);
    } else if (c === '(' || c === '[' || c === '{') depth++;
    else if (c === ')' || c === ']' || c === '}') { if (!depth--) break; }
    else if (c === ',' && !depth) break;
    else if (!depth) out += c;
  }
  return out;
}

/* The string literals in a piece of JavaScript or QML, as the texts they stand for. Literals joined by
 * nothing but "+" are one text, so a long one can be written over two lines. */
function literals(source) {
  const LITERAL = '"(?:[^"\\\\\\n]|\\\\.)*"|\'(?:[^\'\\\\\\n]|\\\\.)*\'';
  const text = (literal) => literal.slice(1, -1).replace(/\\(?:u([0-9a-fA-F]{4})|x([0-9a-fA-F]{2})|(.))/g, (all, u, x, c) => (
    u || x ? String.fromCharCode(parseInt(u || x, 16)) : c === 'n' ? '\n' : c === 't' ? '\t' : c));
  const found = source.match(new RegExp(LITERAL, 'g')) || [];
  const joined = new RegExp(`^\\s*(?:${LITERAL})(?:\\s*\\+\\s*(?:${LITERAL}))*\\s*$`).test(source);
  return joined ? [found.map(text).join('')] : found.map(text);
}

/* Where the string, template or regular expression that opens at `from` closes; -1 if it doesn't (only a
 * template may run past its line), and then what opened it was something else: an apostrophe, a division. */
function closing(source, from) {
  const open = source[from];
  let set = false; /* in a regular expression's [...], where a "/" closes nothing */
  for (let i = from + 1; i < source.length; i++) {
    const c = source[i];
    if (c === '\\') i++;
    else if (c === '\n' && open !== '`') return -1;
    else if (open === '/' && (c === '[' || c === ']')) set = c === '[';
    else if (c === open && !set) return i;
  }
  return -1;
}

/* True if a "/" after this much code opens a regular expression (it divides after a name, a number or a ")"). */
function regexStarts(before) {
  const tail = before.slice(-24).replace(/\s+$/, '');
  return !tail || /[(,=:[!&|?{};+\-*%<>~^]$/.test(tail) || /(?:^|[^\w$.])(?:return|typeof|case|in|of|void|delete|throw)$/.test(tail);
}

/* A JavaScript or QML source without its comments, so a call written in one isn't taken for a text. What's
 * in a string, a template or a regular expression stays as it is ("http://" opens no comment). */
function uncommented(source) {
  let out = '';
  for (let i = 0; i < source.length; i++) {
    const c = source[i], next = source[i + 1];
    if (c === '/' && next === '/') {
      const end = source.indexOf('\n', i);
      i = (end < 0 ? source.length : end) - 1; /* (its line's end is kept) */
    } else if (c === '/' && next === '*') {
      const end = source.indexOf('*/', i + 2);
      i = end < 0 ? source.length : end + 1;
      out += ' ';
    } else if (c === '"' || c === '\'' || c === '`' || (c === '/' && regexStarts(out))) {
      const end = closing(source, i);
      out += end < 0 ? c : source.slice(i, end + 1);
      if (end >= 0) i = end;
    } else out += c;
  }
  return out;
}

/* The texts a JavaScript or QML source asks for by name: every literal in the first argument of a call to
 * one of these functions, so tr(on ? "On" : "Off") gives both. tools/locales.mjs collects the service's and
 * the overlay's with it, and the service the overlay's own. */
function textsIn(source, functions) {
  const found = [];
  const call = new RegExp(`(?:^|[^\\w$])(?:${functions.join('|')})\\(`, 'g');
  source = uncommented(source);
  for (let m = call.exec(source); m; m = call.exec(source)) {
    for (const text of literals(firstArgument(source, call.lastIndex))) if (found.indexOf(text) < 0) found.push(text);
  }
  return found;
}

/* The overlay's own texts: what its QML looks up with tr(). */
function qmlTexts(dir) {
  const found = [];
  for (const file of fs.readdirSync(dir).filter((f) => f.endsWith('.qml')).sort()) {
    for (const text of textsIn(fs.readFileSync(path.join(dir, file), 'utf8'), ['tr'])) if (found.indexOf(text) < 0) found.push(text);
  }
  return found;
}

/* Those of the texts given that the language in use has, by their English; null when it's English. The
 * overlay can't read a file, so the service hands it its words each time it opens. */
function words(texts) {
  if (!strings) return null;
  const out = {};
  for (const english of texts) if (strings[english] !== undefined) out[english] = strings[english];
  return out;
}

module.exports = { tr, tn, problem, shown, use, read, sameFormat, specs, textsIn, qmlTexts, words, tag: () => tag, MAX_TEXT };
