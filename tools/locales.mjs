// Home+'s texts and its languages: which texts there are, whether each language's file can be used, and a
// made-up language for looking at the screens with. A text is one the code looks up by its English: T("...")
// or TN("...") in the launcher (native/src), tr('...'), tn('...') or problem('...') in the service, tr("...")
// in the overlay's QML. Design: docs/plans/2026-12-09-ui-languages-design.md.
//   node tools/locales.mjs collect [--json]   every text, and where it is
//   node tools/locales.mjs check              the sources (a text handed to the screen without a lookup, a text
//                                             no translation could stand in for) and every language's file in
//                                             native/assets/locales: exits 1 on a problem; a text without a
//                                             translation, or a translation without a text, is only reported
//   node tools/locales.mjs pseudo <folder>    writes qps.json there: every text in brackets, accented and a third
//                                             longer (HOMEPLUS_PREVIEW_LANGUAGE=qps renders the screens with it)
import fs from 'node:fs';
import path from 'node:path';
import url from 'node:url';
import { createRequire } from 'node:module';

const root = path.dirname(path.dirname(url.fileURLToPath(import.meta.url)));
const lang = createRequire(import.meta.url)('../service/lang.js'); // the service's reader and its placeholder rule

// The launcher's functions that put a text on the screen, and which of their arguments are texts.
const HELPERS = {
  toast: [0], sheet_open: [0], sheet_add: [0], sheet_add_app: [0], sheet_body: [0], cc_problem: [0],
  settings_row: [0, 1], row: [0, 1, 5], settings_desc: [0], code_sheet: [0], text_render: [2]
};
// Names that are the same in every language: handed to the screen as they are.
const NAMES = new Set(['Home+', 'Stremio', 'Stremio Origin', 'Trakt', 'Jellyfin', 'Plex', 'YouTube', 'TMDB', 'HyperHDR', 'PicCap', 'Home Chooser']);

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
  for (const [dir, part, functions] of [['service', 'service', ['tr', 'tn', 'problem']], ['native/qml', 'overlay', ['tr']]]) {
    for (const file of files(dir, (f) => f.endsWith(part === 'service' ? '.js' : '.qml'))) {
      const source = read(file);
      if (new RegExp(`(?:^|[^\\w$])(?:${functions.join('|')})\\(\\s*\``).test(source)) problems.push(`${file}: a text in backticks: write it in quotes, so it can be found`);
      for (const text of lang.textsIn(source, functions)) add(text, file, part);
    }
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
    for (const file of languages) {
      const result = checkLanguage(path.join(dir, file), texts);
      problems.push(...result.problems);
      for (const note of result.notes) console.log(`  ${note}`);
    }
    if (!problems.length) console.log(`${summary}; ${languages.length} language${languages.length === 1 ? '' : 's'}: ok`);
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
