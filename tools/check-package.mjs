// Checks a built .ipk before it goes to a TV or into a release: everything the TV needs is in it,
// the versions agree, nothing that mustn't ship does, the launcher and the service are 32-bit ARM
// programs, the launcher only calls SDL functions the TV's SDL 2.0.14 has, and the service only
// needs libraries every supported TV has.
//   node tools/check-package.mjs [file.ipk]   (default: dist/<id>_<version>_all.ipk)
import fs from 'node:fs';
import path from 'node:path';
import url from 'node:url';
import zlib from 'node:zlib';

const root = path.dirname(path.dirname(url.fileURLToPath(import.meta.url)));
const readJSON = (p) => JSON.parse(fs.readFileSync(path.join(root, p), 'utf8'));
const appinfo = readJSON('native/appinfo.json');
const svc = readJSON('service/services.json');
const ipk = process.argv[2] || path.join(root, 'dist', `${appinfo.id}_${appinfo.version}_all.ipk`);
const APP = `usr/palm/applications/${appinfo.id}`, SVC = `usr/palm/services/${svc.id}`, PKG = `usr/palm/packages/${appinfo.id}`;

const problems = [];
const check = (ok, problem) => { if (!ok) problems.push(problem); return ok; };

// ar: "!<arch>\n", then for each member a 60-byte header (name, ..., size at 48) and its data, padded to even
function arMembers(buf) {
  if (buf.toString('latin1', 0, 8) !== '!<arch>\n') throw new Error(`${ipk} isn't an .ipk (an ar archive)`);
  const members = new Map();
  for (let at = 8; at + 60 <= buf.length;) {
    const size = parseInt(buf.toString('latin1', at + 48, at + 58), 10);
    members.set(buf.toString('latin1', at, at + 16).trim().replace(/\/$/, ''), buf.subarray(at + 60, at + 60 + size));
    at += 60 + size + (size % 2);
  }
  return members;
}

// tar, as build.mjs writes it (names of 100 bytes at most): path -> { type, mode, data }
function tarEntries(gz) {
  const buf = zlib.gunzipSync(gz), entries = new Map();
  for (let at = 0; at + 512 <= buf.length;) {
    const h = buf.subarray(at, at + 512);
    if (h.every((b) => b === 0)) break;
    const field = (from, to) => h.toString('latin1', from, to).split('\0')[0].trim();
    const size = parseInt(field(124, 136), 8) || 0;
    entries.set(field(0, 100).replace(/\/$/, ''),
      { type: field(156, 157) || '0', mode: parseInt(field(100, 108), 8), data: buf.subarray(at + 512, at + 512 + size) });
    at += 512 + Math.ceil(size / 512) * 512;
  }
  return entries;
}

// the files under a folder of the repo, as paths relative to it (hidden files aren't packaged)
function walk(dir, rel = '') {
  return fs.readdirSync(path.join(root, dir, rel), { withFileTypes: true })
    .filter((e) => !e.name.startsWith('.'))
    .flatMap((e) => (e.isDirectory() ? walk(dir, `${rel}${e.name}/`) : [`${rel}${e.name}`]));
}

// an ELF32 program's sections of a type: { offset, size, link }
function sections(elf, type) {
  const shoff = elf.readUInt32LE(32), shentsize = elf.readUInt16LE(46), shnum = elf.readUInt16LE(48), found = [];
  for (let i = 0; i < shnum; i++) {
    const at = shoff + i * shentsize;
    if (type === null || elf.readUInt32LE(at + 4) === type) {
      found.push({ offset: elf.readUInt32LE(at + 16), size: elf.readUInt32LE(at + 20), link: elf.readUInt32LE(at + 24) });
    }
  }
  return found;
}
const textAt = (elf, at) => elf.toString('latin1', at, elf.indexOf(0, at));

// the dynamic symbols it needs from its libraries
function undefinedSymbols(elf) {
  const [dynsym] = sections(elf, 11); // SHT_DYNSYM
  if (!dynsym) return null;
  const strtab = sections(elf, null)[dynsym.link], names = [];
  for (let at = dynsym.offset + 16; at < dynsym.offset + dynsym.size; at += 16) { // 16-byte Elf32_Sym; the first is empty
    if (elf.readUInt16LE(at + 14) === 0) names.push(textAt(elf, strtab.offset + elf.readUInt32LE(at))); // (else its own)
  }
  return names;
}

// the libraries it needs (DT_NEEDED), and the versions of their functions it asks for ("GLIBC_2.4")
function libraries(elf) {
  const all = sections(elf, null), needed = [], versions = [];
  for (const dyn of sections(elf, 6)) { // SHT_DYNAMIC
    for (let at = dyn.offset; at < dyn.offset + dyn.size && elf.readUInt32LE(at); at += 8) {
      if (elf.readUInt32LE(at) === 1) needed.push(textAt(elf, all[dyn.link].offset + elf.readUInt32LE(at + 4)));
    }
  }
  for (const need of sections(elf, 0x6ffffffe)) { // SHT_GNU_verneed: a list of files, each with a list of versions
    for (let file = need.offset; ; file += elf.readUInt32LE(file + 12)) {
      for (let v = file + elf.readUInt32LE(file + 8); ; v += elf.readUInt32LE(v + 12)) {
        versions.push(textAt(elf, all[need.link].offset + elf.readUInt32LE(v + 8)));
        if (!elf.readUInt32LE(v + 12)) break;
      }
      if (!elf.readUInt32LE(file + 12)) break;
    }
  }
  return { needed, versions };
}

if (!fs.existsSync(ipk)) {
  console.error(`${path.relative(process.cwd(), ipk)} not found: build it first (tools/docker-build.sh, or tools/build-release.sh)`);
  process.exit(1);
}
const ar = arMembers(fs.readFileSync(ipk));
for (const m of ['debian-binary', 'control.tar.gz', 'data.tar.gz']) check(ar.has(m), `the .ipk has no ${m}`);
if (!problems.length) {
  const data = tarEntries(ar.get('data.tar.gz'));
  const file = (p) => (data.get(p) && data.get(p).type === '0' ? data.get(p) : null);
  const json = (p) => { try { return JSON.parse(file(p).data.toString()); } catch (e) { return {}; } };

  // versions: the repo, the file name, the package's control file, appinfo and packageinfo agree
  const { version, id } = appinfo;
  check(path.basename(ipk) === `${id}_${version}_all.ipk`, `${path.basename(ipk)} should be named ${id}_${version}_all.ipk`);
  const controlTar = tarEntries(ar.get('control.tar.gz')), control = controlTar.get('control');
  // names as ares-package writes them (the Homebrew Channel's repository reads control and appinfo.json
  // by them, and finds no ./control)
  for (const [m, entries] of [['control.tar.gz', controlTar], ['data.tar.gz', data]]) {
    const odd = [...entries.keys()].filter((p) => p === '.' || p.startsWith('./') || p.startsWith('/'));
    check(!odd.length, `${m} has names that aren't plain paths (control, usr/...): ${odd.slice(0, 3).join(', ')}`);
  }
  const fields = Object.fromEntries((control ? control.data.toString() : '').split('\n').map((l) => l.split(': ')));
  check(fields.Package === id && fields.Version === version, `control says ${fields.Package} ${fields.Version}, not ${id} ${version}`);
  check(file(`${APP}/appinfo.json`) && file(`${APP}/appinfo.json`).data.equals(fs.readFileSync(path.join(root, 'native/appinfo.json'))),
    `${APP}/appinfo.json isn't native/appinfo.json`);
  const pkginfo = json(`${PKG}/packageinfo.json`);
  check(pkginfo.id === id && pkginfo.version === version && String(pkginfo.services) === svc.id,
    `${PKG}/packageinfo.json should name ${id} ${version} and the service ${svc.id}`);

  // everything the TV needs
  const wanted = [
    ...['appinfo.json', 'homeplus', 'icon.png', 'largeIcon.png', 'splash.png', 'LICENSE', 'LICENSE-cJSON', 'LICENSE-SDL2.txt', 'LICENSE-libjpeg', 'LICENSE-OpenSSL', 'THIRD_PARTY_NOTICES.md', 'panel/panel.html', 'panel.ipk'],
    ...walk('native/assets').map((f) => `assets/${f}`),
    ...walk('native/qml').map((f) => `qml/${f}`),
    ...walk('init.d').map((f) => `init.d/${f}`)
  ].map((f) => `${APP}/${f}`);
  const programs = [svc.executable, 'homeplus-key'], service = [...programs, 'services.json', 'cacert.pem'].map((f) => `${SVC}/${f}`);
  wanted.push(...service);
  for (const f of wanted) check(file(f), `missing: ${f}`);

  // webOS 26's window for the Control Center over other apps: the app the service launches, whole
  const panelApp = JSON.parse(fs.readFileSync(path.join(root, 'native/panel/app/appinfo.json'), 'utf8'));
  const inner = file(`${APP}/panel.ipk`) && tarEntries(arMembers(file(`${APP}/panel.ipk`).data).get('data.tar.gz'));
  for (const f of ['appinfo.json', 'index.html', 'icon.png']) {
    check(inner && inner.has(`usr/palm/applications/${panelApp.id}/${f}`), `panel.ipk has no ${f}`);
  }
  check(fs.readFileSync(path.join(root, 'service/src/service.h'), 'utf8').includes(`"${panelApp.id}"`), `the service launches another app than ${panelApp.id}`);

  // nothing that mustn't ship: more in the service's folder than that (its source; a local config, which can hold
  // sign-ins), the API token, the language in use and the shader programs (the service's to write), tests
  for (const [p, e] of data) {
    const known = e.type !== '0' || !p.startsWith(`${SVC}/`) || service.includes(p);
    check(known && !/(^|\/)(config\.json|api-token|language|shaders\.bin)$/.test(p) && !p.endsWith('.test.js'), `mustn't ship: ${p}`);
  }

  // modes: programs 0755, nothing writable by anyone but root (the service runs as root)
  for (const [p, e] of data) check(!(e.mode & 0o022), `${p} is writable by others (mode ${e.mode.toString(8)})`);
  for (const f of [`${APP}/homeplus`, ...programs.map((f) => `${SVC}/${f}`), ...walk('init.d').map((f) => `${APP}/init.d/${f}`)]) {
    if (file(f)) check(file(f).mode === 0o755, `${f} should be executable (mode 755, not ${file(f).mode.toString(8)})`);
  }

  // every program: 32-bit little-endian ARM
  const program = (p, name, dir) => {
    const elf = file(p) && file(p).data;
    return elf && check(elf.readUInt32BE(0) === 0x7f454c46, `${name} isn't a Linux program (ELF)`) &&
      check(elf[4] === 1 && elf[5] === 1 && elf.readUInt16LE(18) === 40,
        `${name} should be 32-bit ARM, little-endian: the TV's userland is 32-bit (build with make -C ${dir} webos)`) ? elf : null;
  };

  // the launcher: linked only against SDL 2.0.14's functions (LG's extras, like SDL_webOSCursorVisibility, are looked
  // up at run time with dlsym). Older TVs' SDL has fewer (webOS 4's is 2.0.5): CI's compatibility job checks those
  const bin = program(`${APP}/homeplus`, 'homeplus', 'native');
  if (bin) {
    const sdl = new Set();
    const headers = path.join(root, 'native/third_party/SDL2');
    for (const h of fs.readdirSync(headers).filter((f) => f.endsWith('.h'))) {
      for (const m of fs.readFileSync(path.join(headers, h), 'latin1').matchAll(/\bSDLCALL\s+(SDL_\w+)\s*\(/g)) sdl.add(m[1]);
    }
    const needs = undefinedSymbols(bin);
    if (check(needs, 'homeplus has no dynamic symbol table')) {
      const newer = needs.filter((s) => s.startsWith('SDL_') && !sdl.has(s));
      check(!newer.length, `homeplus calls SDL functions the TV's SDL 2.0.14 doesn't have: ${newer.join(', ')}`);
    }
  }

  // the service: LG's luna library and GLib, zlib and the C library, none newer than webOS 4's. OpenSSL is linked in,
  // as its version on the TVs differs from webOS to webOS. What the keys run needs the C library alone: it's to be quick
  const C = ['libc.so.6', 'libgcc_s.so.1', 'ld-linux.so.3'];
  const TV = [...C, 'libluna-service2.so.3', 'libglib-2.0.so.0', 'libz.so.1', 'libm.so.6', 'libpthread.so.0', 'libdl.so.2', 'librt.so.1'];
  for (const name of programs) {
    const elf = program(`${SVC}/${name}`, name, 'service');
    if (!elf) continue;
    const { needed, versions } = libraries(elf), other = needed.filter((l) => !(name === svc.executable ? TV : C).includes(l));
    check(needed.length && !other.length, `${name} needs libraries the TVs may not have: ${other.join(', ') || 'none listed'}`);
    const newer = versions.map((v) => /^GLIBC_2\.(\d+)/.exec(v)).filter((m) => m && Number(m[1]) > 24).map((m) => m[0]);
    check(!newer.length, `${name} needs a newer C library than webOS 4's (2.24): ${newer.join(', ')}`);
    if (name === svc.executable) check(elf.includes(version), `${name} isn't version ${version}: build it again (make -C service webos)`);
  }
  if (!problems.length) console.log(`${path.basename(ipk)}: ${data.size} entries, ${(fs.statSync(ipk).size / 1e6).toFixed(1)} MB, version ${version}: ok`);
}
if (problems.length) {
  console.error(`${path.basename(ipk)}:\n${problems.map((p) => `  ✗ ${p}`).join('\n')}`);
  process.exit(1);
}
