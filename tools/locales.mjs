// Home+'s texts and its languages: which texts there are, whether each language's file can be used, and a
// made-up language for looking at the screens with. A text is one the code looks up by its English: T("...")
// or TN("...") in the launcher (native/src), tr('...'), tn('...') or problem('...') in the service, tr("...")
// in the overlay's QML. Design: docs/plans/2026-12-09-ui-languages-design.md.
//   node tools/locales.mjs collect [--json]   every text, and where it is
//   node tools/locales.mjs check              the sources (a text handed to the screen without a lookup, a text
//                                             no translation could stand in for) and every language's file in
//                                             native/assets/locales: exits 1 on a problem; a text without a
//                                             translation, or a translation without a text, is only reported
//   node tools/locales.mjs check --width <program>   and each translation measured where its English is drawn
//                                             (native/test/text-places.tsv), by the launcher's own layout: the
//                                             program is native/build/host/text-width (make -C native test).
//                                             --unplaced lists the launcher's texts it can measure nowhere
//   node tools/locales.mjs pseudo <folder>    writes qps.json there: every text in brackets, accented and a third
//                                             longer (HOMEPLUS_PREVIEW_LANGUAGE=qps renders the screens with it)
//   node tools/locales.mjs places <notes>     writes native/test/text-places.tsv from what the launcher noted in
//                                             a whole run of the scenes (tools/native-preview/run.sh does it);
//                                             exits 1, and writes nothing, if an English text had to be cut
import fs from 'node:fs';
import { execFileSync } from 'node:child_process';
import path from 'node:path';
import url from 'node:url';
import * as lang from './locale-lib.mjs'; // standalone locale reader and placeholder rule

const root = path.dirname(path.dirname(url.fileURLToPath(import.meta.url)));

// The launcher's functions that put a text on the screen, and which of their arguments are texts.
const HELPERS = {
  toast: [0], sheet_open: [0], sheet_add: [0], sheet_add_app: [0], sheet_body: [0], cc_problem: [0],
  settings_row: [0, 1], row: [0, 1, 5], settings_desc: [0], code_sheet: [0], text_render: [2]
};
// Names that are the same in every language: handed to the screen as they are.
const NAMES = new Set(['Home+', 'Stremio', 'Stremio Origin', 'Trakt', 'Jellyfin', 'Plex', 'Emby', 'YouTube', 'TMDB', 'HyperHDR', 'PicCap', 'Home Chooser']);

const ESCAPES = { n: 10, t: 9, r: 13, a: 7, b: 8, f: 12, v: 11 };
const hex = (c) => c !== undefined && /[0-9a-fA-F]/.test(c);

// One C string literal, from its opening quote: its bytes ("\xE2\x80\x99" is three) and where it ends.
function cLiteral(source, at) {
  const bytes = [];
  let i = at + 1;
  while (i < source.length && source[i] !== '"') {
    if (source[i] !== '\\') {
      const char = String.fromCodePoint(source.codePointAt(i));
      bytes.push(...Buffer.from(char));
      i += char.length;
      continue;
    }
    const e = source[i + 1];
    if (e === 'x') {
      let j = i + 2;
      while (hex(source[j])) j++;
      bytes.push(parseInt(source.slice(i + 2, j), 16) & 255);
      i = j;
    } else if (/[0-7]/.test(e)) {
      let j = i + 1;
      while (j < i + 4 && /[0-7]/.test(source[j])) j++;
      bytes.push(parseInt(source.slice(i + 1, j), 8) & 255);
      i = j;
    } else if (e === 'u' || e === 'U') {
      const digits = e === 'u' ? 4 : 8;
      bytes.push(...Buffer.from(String.fromCodePoint(parseInt(source.slice(i + 2, i + 2 + digits), 16))));
      i += 2 + digits;
    } else {
      bytes.push(e in ESCAPES ? ESCAPES[e] : e.charCodeAt(0));
      i += 2;
    }
  }
  return { bytes, end: i + 1 };
}

// Every string literal of a C source: the text it stands for (adjacent literals are one, as the compiler
// joins them), where it starts and ends, its line, and the calls and brackets it's inside, outermost first,
// each with which argument it's in: [{ name, arg }] ("" for plain brackets, "{" and "[" for those).
export function cStrings(source) {
  const found = [], stack = [];
  let run = null, word = '', line = 1;
  const close = () => { if (run) found.push(run); run = null; };
  for (let i = 0; i < source.length;) {
    const c = source[i];
    if (c === '\n') { line++; i++; continue; }
    if (c === ' ' || c === '\t' || c === '\r' || c === '\\') { i++; continue; }
    if (c === '/' && (source[i + 1] === '*' || source[i + 1] === '/')) {
      const end = source[i + 1] === '*' ? source.indexOf('*/', i + 2) + 2 : source.indexOf('\n', i);
      const next = end < 2 ? source.length : end;
      line += source.slice(i, next).split('\n').length - 1;
      i = next;
      continue;
    }
    if (c === '"') {
      const literal = cLiteral(source, i);
      if (run) {
        run.bytes.push(...literal.bytes);
        run.end = literal.end;
      } else run = { bytes: literal.bytes, start: i, end: literal.end, line, stack: stack.map((f) => ({ name: f.name, arg: f.arg })) };
      i = literal.end;
      continue;
    }
    close(); // anything but space, a comment or another literal ends a run of them
    if (c === '#') { // #include "home.h" names a file
      const directive = /^#\s*(\w+)/.exec(source.slice(i, i + 40));
      if (directive && directive[1] === 'include') { i = source.indexOf('\n', i) < 0 ? source.length : source.indexOf('\n', i); continue; }
      i++;
    } else if (c === '\'') {
      for (i++; i < source.length && source[i] !== '\''; i++) if (source[i] === '\\') i++;
      i++;
      word = '';
    } else if (/[A-Za-z_]/.test(c)) {
      let j = i + 1;
      while (j < source.length && /\w/.test(source[j])) j++;
      word = source.slice(i, j);
      i = j;
    } else {
      if (c === '(') stack.push({ name: word, arg: 0 });
      else if (c === '[' || c === '{') stack.push({ name: c, arg: 0 });
      else if (c === ')' || c === ']' || c === '}') stack.pop();
      else if (c === ',' && stack.length) stack[stack.length - 1].arg++;
      word = '';
      i++;
    }
  }
  close();
  return found.map((r) => ({ text: Buffer.from(r.bytes).toString('utf8'), start: r.start, end: r.end, line: r.line, stack: r.stack }));
}

const marked = (s) => s.stack.some((f) => f.name === 'T' || f.name === 'TN');
// A literal handed straight to one of the helpers: the call it's an argument of takes a text there.
function bare(s) {
  const call = s.stack.filter((f) => f.name !== '').pop();
  return !marked(s) && call !== undefined && HELPERS[call.name] !== undefined && HELPERS[call.name].includes(call.arg) &&
    /\p{L}/u.test(s.text) && !NAMES.has(s.text);
}

const files = (dir, test) => fs.readdirSync(path.join(root, dir)).filter(test).sort().map((f) => `${dir}/${f}`);
const read = (file) => fs.readFileSync(path.join(root, file), 'utf8');

// Every text Home+ looks up, with where it is and which part asks for it; and what's wrong in the sources.
export function collect() {
  const texts = new Map(), problems = [];
  const add = (text, where, part) => {
    if (!texts.has(text)) texts.set(text, { where: [], parts: [] });
    const t = texts.get(text);
    t.where.push(where);
    if (!t.parts.includes(part)) t.parts.push(part);
  };
  for (const file of files('native/src', (f) => /\.[ch]$/.test(f))) {
    for (const s of cStrings(read(file))) {
      if (marked(s)) add(s.text, `${file}:${s.line}`, 'launcher');
      else if (bare(s)) problems.push(`${file}:${s.line}: "${s.text}" goes to the screen without T()`);
    }
  }
  const nativeService = process.env.HOMEPLUS_LOCALES_NATIVE === '1' || !fs.existsSync(path.join(root, 'service/service.js'));
  if (nativeService) {
    const svcSrcDir = path.join(root, 'service/src');
    // C service lookup functions/macros and which argument carries the English literal
    const SVC_FNS = { tr: 0, tn: 0, problem: 0, lang_tr: 0, lang_tn: 0, lang_problem: 0, tr_fmt: 2, lang_tr_fmt: 2, problem_fmt: 2, lang_problem_fmt: 2 };
    if (fs.existsSync(svcSrcDir)) {
      for (const file of files('service/src', (f) => /\.[ch]$/.test(f))) {
        for (const s of cStrings(read(file))) {
          const call = s.stack.filter((f) => f.name !== '').pop();
          if (call && SVC_FNS[call.name] !== undefined && call.arg === SVC_FNS[call.name]) add(s.text, `${file}:${s.line}`, 'service');
        }
      }
    }
  } else {
    for (const file of files('service', (f) => f.endsWith('.js'))) {
      const source = read(file);
      if (/(?:^|[^\w$])(?:tr|tn|problem)\(\s*`/.test(source)) problems.push(`${file}: a text in backticks: write it in quotes, so it can be found`);
      for (const text of lang.textsIn(source, ['tr', 'tn', 'problem'])) add(text, file, 'service');
    }
  }
  for (const file of files('native/qml', (f) => f.endsWith('.qml'))) {
    const source = read(file);
    if (/(?:^|[^\w$])tr\(\s*`/.test(source)) problems.push(`${file}: a text in backticks: write it in quotes, so it can be found`);
    for (const text of lang.textsIn(source, ['tr'])) add(text, file, 'overlay');
  }
  for (const [text, t] of texts) {
    const specs = lang.specs(text), where = t.where[0];
    if (!text) problems.push(`${where}: an empty text`);
    else if (!specs) problems.push(`${where}: "${text}" has a % that isn't a placeholder, so no translation of it could be used`);
    else if (t.parts.includes('service') && specs.some((s) => s.spec !== 's' && s.spec !== 'd')) problems.push(`${where}: "${text}": the service fills only %s and %d`);
    else if (t.parts.includes('overlay') && (specs.length > 1 || specs.some((s) => s.spec !== 's'))) problems.push(`${where}: "${text}": the overlay fills one %s at most`);
    if (Buffer.byteLength(text) > lang.MAX_TEXT) problems.push(`${where}: "${text.slice(0, 40)}..." is over ${lang.MAX_TEXT} bytes`);
  }
  return { texts, problems };
}

// A language's file against the texts: what makes it unusable (problems), and what's only worth knowing.
export function checkLanguage(file, texts) {
  const problems = [], notes = [], name = path.basename(file);
  let language;
  try { language = lang.read(file); } catch (e) { return { problems: [`${name}: ${e.message}`], notes }; }
  const data = JSON.parse(fs.readFileSync(file, 'utf8'));
  if (typeof data.name !== 'string' || !data.name.trim() || data.name.length > 40) problems.push(`${name}: "name" is the language's own name for itself, 40 characters at most`);
  if (data.status !== 'draft' && data.status !== 'checked') problems.push(`${name}: "status" is "draft" or "checked"`);
  for (const d of language.dropped) problems.push(`${name}: "${d.english}": ${d.why}`);
  for (const english of Object.keys(language.strings)) {
    const text = language.strings[english];
    if (text.split('\n').length > english.split('\n').length) problems.push(`${name}: "${english}": more lines than the English text has (a sheet draws only so many)`);
    if (text.includes('%%') && !english.includes('%')) problems.push(`${name}: "${english}": %% would show as two percent signs here`);
  }
  const unused = Object.keys(language.strings).filter((english) => !texts.has(english));
  const missing = [...texts.keys()].filter((english) => language.strings[english] === undefined);
  if (unused.length) notes.push(`${name}: ${unused.length} for texts Home+ no longer has: ${unused.slice(0, 5).map((t) => `"${t}"`).join(', ')}${unused.length > 5 ? ', ...' : ''}`);
  if (missing.length) notes.push(`${name}: ${missing.length} of ${texts.size} texts have no translation: ${missing.slice(0, 5).map((t) => `"${t}"`).join(', ')}${missing.length > 5 ? ', ...' : ''}`);
  return { problems, notes };
}

const ACCENTS = { a: 'á', e: 'é', i: 'í', o: 'ó', u: 'ú', A: 'Á', E: 'É', I: 'Í', O: 'Ó', U: 'Ú', c: 'ç', n: 'ñ', y: 'ý' };
// A text as the made-up language has it: in brackets, its letters accented, a third longer, its placeholders
// and line breaks as they were. A text that a buffer cut short shows without its closing bracket, and one
// nobody looked up shows without any.
export function pseudoText(english) {
  if (!/\p{L}/u.test(english.replace(/%(?:\d+\$)?[-+ #0-9.hlzjtL]*[diouxXeEfgGcs]/g, ''))) return english;
  let letters = 0;
  const body = english.split(/(%%|%(?:\d+\$)?[-+ #0-9.hlzjtL]*[diouxXeEfgGcs]|\n)/).map((piece, i) => {
    if (i % 2) return piece;
    letters += piece.length;
    return piece.replace(/[aeiouAEIOUcny]/g, (c) => ACCENTS[c]);
  }).join('');
  return `[${body}${letters > 3 ? ` ${'é'.repeat(Math.ceil(letters / 3) - 1)}` : ''}]`;
}

export function pseudo(texts) {
  const strings = {};
  for (const english of [...texts.keys()].sort()) strings[english] = pseudoText(english);
  return { name: '[Tést Lánguágé]', status: 'draft', strings };
}

// ---- Where texts are drawn, and whether a translation fits there. Asked to (HOMEPLUS_TEXT_PLACES), the
// launcher notes each text it draws with a limit (gfx.c: note_place): the font, the size, the limit in
// pixels, whether it had to be cut, the words. Of a whole run of the scenes, `places` keeps the lines whose
// words are Home+'s own, and `check --width` measures each translation where its English is drawn.

const PLACES = 'native/test/text-places.tsv';
const PLACEHOLDER = /%%|%(?:(\d+)\$)?[-+ #0-9.hlzjtL]*[diouxXeEfgGcs]/g;
const WIDE = /[\p{Script=Han}\p{Script=Hiragana}\p{Script=Katakana}\p{Script=Hangul}\u3000-\u303F\uFF00-\uFFEF]/gu; /* a full width each */
const escaped = (s) => s.replace(/[\\\n\t]/g, (c) => (c === '\n' ? '\\n' : c === '\t' ? '\\t' : '\\\\'));
const unescaped = (s) => s.replace(/\\(.)/g, (m, c) => (c === 'n' ? '\n' : c === 't' ? '\t' : c));
const quoted = (s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&'); /* for a regular expression */
const holders = (text) => [...text.matchAll(PLACEHOLDER)].filter((m) => m[0] !== '%%');

// A places file's lines, or the launcher's notes (which also say whether the text was cut).
// limit is pixels, or pixelsxlines for a wrapped block (e.g. 900x8).
export function placeLines(text) {
  return text.split('\n').filter((l) => l && !l.startsWith('#')).map((l) => {
    const f = l.split('\t');
    const [lim, lns] = f[2].split('x');
    return { font: f[0], size: Number(f[1]), limit: Number(lim), lines: lns ? Number(lns) : 0, cut: f.length > 4 && f[3] === '1', words: unescaped(f[f.length - 1]) };
  });
}

// Tells which of Home+'s texts a drawn line (or wrapped multi-line block) is: the text, one of its lines,
// or either with its placeholders filled in: { english, line, args, first }, first being how many
// placeholders the lines before it have (line is -1 for a whole multi-line text). Null for what isn't Home+'s.
export function matcher(texts) {
  const plain = new Map(), formats = [], wholePlain = new Map(), wholeFormats = [];
  const addFormat = (list, text, english, line, first) => {
    if ((text.replace(PLACEHOLDER, '').match(/\p{L}/gu) || []).length < 2) return; // (fewer: nothing to tell it by)
    let pattern = '', last = 0;
    for (const m of text.matchAll(PLACEHOLDER)) {
      pattern += quoted(text.slice(last, m.index)) + (m[0] === '%%' ? '%' : /[diouxX]$/.test(m[0]) ? '(-?\\d+)' : '(.+?)');
      last = m.index + m[0].length;
    }
    list.push({ english, line, first, says: text.replace(PLACEHOLDER, '').length, pattern: new RegExp(`^${pattern}${quoted(text.slice(last))}$`, 's') });
  };
  for (const whole of [true, false]) { // a text of its own, before the same words as a line of another
    for (const english of texts.keys()) {
      const lines = english.split('\n');
      if ((lines.length === 1) !== whole) continue;
      if (lines.length > 1) {
        const found = holders(english);
        if (!found.length) wholePlain.set(english, { english, line: -1, first: 0 });
        else addFormat(wholeFormats, english, english, -1, 0);
      }
      let first = 0;
      lines.forEach((text, line) => {
        const found = holders(text);
        if (!found.length) {
          if (text && !plain.has(text)) plain.set(text, { english, line, first });
        } else {
          addFormat(formats, text, english, line, first);
        }
        first += found.length;
      });
    }
  }
  formats.sort((a, b) => b.says - a.says); // the one that says the most first: "Open %s" comes late
  wholeFormats.sort((a, b) => b.says - a.says);
  return (words) => {
    if (words.includes('\n')) {
      const same = wholePlain.get(words);
      if (same) return Object.assign({ args: [] }, same);
      for (const f of wholeFormats) {
        const m = f.pattern.exec(words);
        if (m) return { english: f.english, line: -1, first: 0, args: m.slice(1) };
      }
      return null;
    }
    const same = plain.get(words);
    if (same) return Object.assign({ args: [] }, same);
    for (const f of formats) {
      const m = f.pattern.exec(words);
      if (m) return { english: f.english, line: f.line, first: f.first, args: m.slice(1) };
    }
    return null;
  };
}

// The places file for a run's notes: each of Home+'s texts where it was drawn, once, in order; and those
// that had to be cut there, which no English text may be. A version in a text is written 0.0.0, so a
// release doesn't change the file.
export function places(notes, texts, version) {
  const find = matcher(texts), rows = new Map(), cut = new Set();
  const record = (d, words, m, lines) => {
    const shown = version && m.args.includes(version) ? words.split(version).join('0.0.0') : words;
    const lim = lines > 0 ? `${d.limit}x${lines}` : String(d.limit);
    const line = [d.font, d.size, lim, escaped(shown)].join('\t');
    rows.set(line, [shown, d.font, d.size, d.limit, lines]);
  };
  for (const d of placeLines(notes)) {
    const m = find(d.words);
    if (m) {
      if (d.cut) {
        cut.add(d.lines > 0
          ? `"${d.words}" doesn't fit in ${d.lines} lines of ${d.limit} px: ${d.font} at ${d.size} px`
          : `"${d.words}" is cut where it's drawn: ${d.font} at ${d.size} px has ${d.limit} px there`);
      }
      record(d, d.words, m, d.lines);
      continue;
    }
    // A wrapped block built by joining independent texts with \n (e.g. About's three lines).
    if (d.lines > 0 && d.words.includes('\n')) {
      const parts = d.words.split('\n').filter(Boolean);
      const perPart = Math.max(1, d.lines - (parts.length - 1));
      let any = false;
      for (const part of parts) {
        const pm = find(part);
        if (!pm) continue;
        any = true;
        record(d, part, pm, perPart);
      }
      if (any && d.cut) cut.add(`"${d.words}" doesn't fit in ${d.lines} lines of ${d.limit} px: ${d.font} at ${d.size} px`);
    }
  }
  const order = (a, b) => { for (let i = 0; i < 5; i++) if (a[1][i] !== b[1][i]) return a[1][i] < b[1][i] ? -1 : 1; return 0; };
  return { lines: [...rows].sort(order).map(([line]) => line), cut: [...cut] };
}

// A translation's text (or line of it) as it'll be drawn in place of an English one: its placeholders filled
// with what the English had there, which is said in the language too when it's one of Home+'s own texts.
// known: what's been seen in the text's placeholders, for those on its other lines.
function drawnLine(translation, m, known, strings) {
  let next = 0;
  const said = (arg) => (strings[arg] !== undefined ? strings[arg] : arg);
  const filled = translation.replace(PLACEHOLDER, (all, num) => {
    if (all === '%%') return '%';
    const at = num ? num - 1 : next++, arg = at >= m.first && at < m.first + m.args.length ? m.args[at - m.first] : known[at];
    return arg === undefined ? all : said(arg);
  });
  return m.line < 0 ? filled : filled.split('\n')[m.line];
}

// Whether each of a language's texts fits where its English is drawn. measure(lines) answers the width in
// pixels of each single-line { font, size, limit, words } (with its 4 px of margin), or { lines, width }
// (wrapped line count and widest wrapped line in pixels) when lines > 0 (native/test/text_width.c). A Chinese,
// Japanese or Korean character counts as one full width: the fonts here have none, and the TV's are that wide.
export function checkWidths(placesText, texts, language, measure) {
  const find = matcher(texts), problems = [], known = new Map(), rows = [];
  for (const place of placeLines(placesText)) {
    const m = find(place.words);
    if (!m) continue; /* (a text that has changed since: stalePlaces) */
    if (!known.has(m.english)) known.set(m.english, []);
    m.args.forEach((arg, i) => { if (known.get(m.english)[m.first + i] === undefined) known.get(m.english)[m.first + i] = arg; });
    rows.push({ place, m });
  }
  const single = [], wrapped = [], wideWrapped = [];
  for (const { place, m } of rows) {
    const translation = language.strings[m.english];
    if (translation === undefined && !m.args.some((arg) => language.strings[arg] !== undefined)) continue; // as the English is, which fits
    const words = drawnLine(translation === undefined ? m.english : translation, m, known.get(m.english), language.strings);
    if (!words) continue;
    const wide = (words.match(WIDE) || []).length;
    if (place.lines > 0) {
      if (wide) wideWrapped.push({ place, english: m.english, words });
      else wrapped.push({ place, english: m.english, words });
    } else {
      single.push({ place, english: m.english, words, wide });
    }
  }
  const seen = new Set();
  const addProblem = (p) => { if (!seen.has(p)) { seen.add(p); problems.push(p); } };
  if (single.length) {
    const widths = measure(single.map((a) => ({ font: a.place.font, size: a.place.size, limit: a.place.limit, lines: 0, words: a.words.replace(WIDE, '') })));
    single.forEach((a, i) => {
      const width = Math.max(0, widths[i] - 4) + Math.ceil(a.wide * a.place.size), where = `${a.place.font} at ${a.place.size} px`;
      if (width > a.place.limit) addProblem(`${language.tag}.json: ${JSON.stringify(a.english)}: ${JSON.stringify(a.words)} is ${width} px wide where there's room for ${a.place.limit} (${where})`);
    });
  }
  if (wrapped.length) {
    const measured = measure(wrapped.map((a) => ({ font: a.place.font, size: a.place.size, limit: a.place.limit, lines: a.place.lines, words: a.words })));
    wrapped.forEach((a, i) => {
      const m = typeof measured[i] === 'number' ? { lines: measured[i], width: 0 } : measured[i];
      const where = `${a.place.font} at ${a.place.size} px`;
      if (m.lines > a.place.lines) {
        addProblem(`${language.tag}.json: ${JSON.stringify(a.english)}: wraps to ${m.lines} lines of ${a.place.limit} px where there's room for ${a.place.lines} (${where})`);
      }
      if (m.width > a.place.limit) {
        addProblem(`${language.tag}.json: ${JSON.stringify(a.english)}: has a line ${m.width} px wide where there's room for ${a.place.limit} (${where})`);
      }
    });
  }
  if (wideWrapped.length) {
    // Without CJK fonts in the build image, estimate each CJK paragraph's wrapped lines at one em per wide char.
    const queries = [], spans = [];
    for (const a of wideWrapped) {
      const paras = a.words.split('\n');
      spans.push({ a, start: queries.length, count: paras.length });
      for (const p of paras) queries.push({ font: a.place.font, size: a.place.size, limit: a.place.limit, lines: 0, words: p.replace(WIDE, ''), wide: (p.match(WIDE) || []).length });
    }
    const widths = measure(queries);
    for (const { a, start, count } of spans) {
      let total = 0;
      for (let j = start; j < start + count; j++) {
        const w = Math.max(0, widths[j] - 4) + Math.ceil(queries[j].wide * a.place.size);
        total += Math.max(1, Math.ceil(w / a.place.limit));
      }
      if (total > a.place.lines) {
        const where = `${a.place.font} at ${a.place.size} px`;
        addProblem(`${language.tag}.json: ${JSON.stringify(a.english)}: wraps to ${total} lines of ${a.place.limit} px where there's room for ${a.place.lines} (${where})`);
      }
    }
  }
  return { problems, measured: single.length + wrapped.length + wideWrapped.length };
}

// How many of the places are of words Home+ no longer has: a text reworded since the scenes were rendered.
export function stalePlaces(placesText, texts) {
  const find = matcher(texts);
  return placeLines(placesText).filter((p) => !find(p.words)).length;
}

// The launcher's texts that no place is known for, so no translation of them is measured: drawn without a
// limit, or as a piece of a line, or in no scene.
export function unplaced(placesText, texts) {
  const find = matcher(texts), placed = new Set();
  for (const p of placeLines(placesText)) {
    const m = find(p.words);
    if (m) placed.add(m.english);
  }
  return [...texts].filter(([english, t]) => t.parts.includes('launcher') && !placed.has(english)).map(([english]) => english).sort();
}

// Measures with the launcher's own layout: native/test/text_width.c, built by `make -C native test`.
export function measureWith(program) {
  return (lines) => {
    const input = `${lines.map((l) => [l.font, l.size, l.lines > 0 ? `${l.limit}x${l.lines}` : l.limit, escaped(l.words)].join('\t')).join('\n')}\n`;
    const rows = execFileSync(program, [path.join(root, 'native', 'assets', 'fonts')], { input, encoding: 'utf8', maxBuffer: 16 << 20 }).trim().split('\n');
    if (rows.length !== lines.length) throw new Error(`${program} gave ${rows.length} measurements for ${lines.length} texts`);
    return rows.map((row, i) => {
      if (lines[i].lines > 0) {
        const parts = row.split('\t').map(Number);
        if (parts.length !== 2 || parts.some(Number.isNaN)) throw new Error(`${program} gave ${JSON.stringify(row)} for a wrapped text`);
        return { lines: parts[0], width: parts[1] };
      }
      const width = Number(row);
      if (!row || Number.isNaN(width)) throw new Error(`${program} gave ${JSON.stringify(row)} for a text`);
      return width;
    });
  };
}

function main(args) {
  const { texts, problems } = collect();
  const count = (part) => [...texts.values()].filter((t) => t.parts.includes(part)).length;
  const summary = `${texts.size} texts: ${count('launcher')} in the launcher, ${count('service')} in the service, ${count('overlay')} in the overlay`;
  if (args[0] === 'collect') {
    if (args.includes('--json')) console.log(JSON.stringify(Object.fromEntries([...texts].sort()), null, 1));
    else console.log(summary);
  } else if (args[0] === 'check') {
    const dir = path.join(root, 'native', 'assets', 'locales');
    const languages = fs.existsSync(dir) ? fs.readdirSync(dir).filter((f) => f.endsWith('.json')).sort() : [];
    const program = args.includes('--width') ? args[args.indexOf('--width') + 1] : null;
    const known = fs.existsSync(path.join(root, PLACES)) ? read(PLACES) : null;
    if (args.includes('--width') && (!program || known === null)) problems.push(program ? `${PLACES} is missing: render the scenes (tools/test.sh screens)` : '--width takes the program that measures: native/build/host/text-width');
    const fit = program && known !== null;
    let measured = 0;
    for (const file of languages) {
      const result = checkLanguage(path.join(dir, file), texts);
      problems.push(...result.problems);
      for (const note of result.notes) console.log(`  ${note}`);
      let language = null;
      try { language = fit ? lang.read(path.join(dir, file)) : null; } catch (e) { /* said above */ }
      if (!language) continue;
      const widths = checkWidths(known, texts, language, measureWith(path.resolve(program)));
      problems.push(...widths.problems);
      measured += widths.measured;
    }
    const stale = fit ? stalePlaces(known, texts) : 0;
    if (stale) console.log(`  ${stale} of the places in ${PLACES} are of words Home+ no longer has: render the scenes again (tools/test.sh screens)`);
    const nowhere = fit ? unplaced(known, texts) : [];
    if (nowhere.length) console.log(`  ${nowhere.length} of the launcher's texts are measured nowhere: no scene draws them with a limit${args.includes('--unplaced') ? ':' : ' (--unplaced lists them)'}`);
    if (args.includes('--unplaced')) for (const english of nowhere) console.log(`    ${JSON.stringify(english)}`);
    if (!problems.length) {
      console.log(`${summary}; ${languages.length} language${languages.length === 1 ? '' : 's'}${fit ? `, ${measured} of their texts measured in ${placeLines(known).length} places` : ''}: ok`);
    }
  } else if (args[0] === 'places' && args[1]) {
    const result = places(fs.readFileSync(args[1], 'utf8'), texts, JSON.parse(read('native/appinfo.json')).version);
    problems.push(...result.cut);
    if (!result.cut.length) { // (the list stays as it was until English fits everywhere)
      fs.writeFileSync(path.join(root, PLACES), [
        '# Where each of Home+\'s texts is drawn with a limit: the font, its size, the limit in pixels, the words.',
        '# Written by tools/locales.mjs places at the end of a whole run of the scenes (tools/test.sh screens).'
      ].concat(result.lines).join('\n') + '\n');
      console.log(`${PLACES}: ${result.lines.length} places`);
    }
  } else if (args[0] === 'pseudo' && args[1]) {
    fs.mkdirSync(args[1], { recursive: true });
    fs.writeFileSync(path.join(args[1], 'qps.json'), `${JSON.stringify(pseudo(texts), null, 1)}\n`);
    console.log(`${path.join(args[1], 'qps.json')}: ${texts.size} texts`);
  } else {
    console.error(read('tools/locales.mjs').split('\n').filter((l) => l.startsWith('//   ')).map((l) => l.slice(3)).join('\n')); // the commands above
    process.exit(2);
  }
  if (problems.length && args[0] !== 'collect') {
    console.error(`texts:\n${problems.map((p) => `  ✗ ${p}`).join('\n')}`);
    process.exit(1);
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === url.fileURLToPath(import.meta.url)) main(process.argv.slice(2));
