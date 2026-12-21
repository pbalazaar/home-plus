/* Pure locale helpers shared by build/test tooling (tools/locales.mjs) without depending on service/lang.js.
 * Keeps the exact validation and extraction rules of service/lang.js and native/src/lang.c
 * (verified against test/fixtures/placeholders.json). */
import fs from 'node:fs';
import path from 'node:path';

export const MAX_FILE = 512 * 1024;
export const MAX_TEXT = 2000; /* bytes */
export const MAX_SPECS = 8;

const TAG = /^[A-Za-z]{2}(?:[A-Za-z0-9-]{0,12}[A-Za-z0-9])?$/; /* "de", "pt-BR", "zh-Hans": a file's name, and no path */
/* One conversion: a number ("%2$s") or none, what stands before the conversion, kept as written, and it. */
const SPEC = /%(?:(\d+)\$)?([-+ #0-9.hlzjtL]{0,10})([diouxXeEfgGcs])/y;
const TMDB = /^[a-z]{2}-[A-Z]{2}$/; /* the tag TMDB is asked in: a language and a country */

/* A format's conversions, in order; null if it has a "%" that starts none ("%%" is a percent sign), or
 * more of them than any text of Home+'s. */
export function specs(text) {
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
export function sameFormat(english, translation) {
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

/* Reads a language's file: { tag, name, status, tmdb, strings, dropped }. strings holds the entries that can
 * be used and dropped the others, each with why; tmdb is the tag TMDB is asked in for it ("de-DE"), English's
 * if the file names none. Throws for a file that can't be used at all. */
export function read(file) {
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
    tmdb: typeof data.tmdb === 'string' && TMDB.test(data.tmdb) ? data.tmdb : 'en-US',
    strings: taken,
    dropped
  };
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
 * one of these functions, so tr(on ? "On" : "Off") gives both. */
export function textsIn(source, functions) {
  const found = [];
  const call = new RegExp(`(?:^|[^\\w$])(?:${functions.join('|')})\\(`, 'g');
  source = uncommented(source);
  for (let m = call.exec(source); m; m = call.exec(source)) {
    for (const text of literals(firstArgument(source, call.lastIndex))) if (found.indexOf(text) < 0) found.push(text);
  }
  return found;
}

/* The overlay's own texts: what its QML looks up with tr(). */
export function qmlTexts(dir) {
  const found = [];
  for (const file of fs.readdirSync(dir).filter((f) => f.endsWith('.qml')).sort()) {
    for (const text of textsIn(fs.readFileSync(path.join(dir, file), 'utf8'), ['tr'])) if (found.indexOf(text) < 0) found.push(text);
  }
  return found;
}
