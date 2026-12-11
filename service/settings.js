/* Settings over other apps: the launcher's Settings pages (native/src/settings.c) as data, for the Control
 * Center that opens over what's playing (native/qml/SettingsPanel.qml only draws them). The pages, rows and
 * words are the launcher's: test/qml-sizes.test.js keeps them the same. A row's set() is left out of the
 * answer, so all the panel can do is ask for a row by its id. What can't be done over an app (a sign-in's
 * codes, Hidden Apps, About's QR codes and notices, Remove Home+) opens Home+ on its page.
 *
 * A row's kind: step (OK, Left and Right change it), check (a choice: OK picks it), tint (colours: Left and
 * Right pick one), home (OK opens Home+ on `page`), app (OK opens `app`). A row that `closes` closes the
 * panel once it's done: what it opens comes up under the panel (Home Chooser's question, for Home Button).
 */
'use strict';

const { tr, tn, tag } = require('./lang');

const DIM = [1, 2, 5, 10, -1], OFF = [5, 10, 20, 30, 60, -1]; /* minutes; -1: never */
const DIM_DEFAULT = 2, OFF_DEFAULT = 10; /* home.h: IDLE_DIM_MS, IDLE_OFF_MS */
const DETAILS = [['off', tn('Off')], ['compact', tn('Compact')], ['full', tn('Full')]];
const LOOKS = [['default', tn('Default'), tn('Each app’s own colours.')], ['dark', tn('Dark'), tn('Each logo on a dark tile.')],
  ['clear', tn('Clear'), tn('Frosted glass, with white logos.')], ['tinted', tn('Tinted'), tn('Glass in a colour, with the logo in a pale tint of it.')]];
const TINTS = [[tn('Red'), '#ff453a'], [tn('Orange'), '#ff9f0a'], [tn('Yellow'), '#ffd60a'], [tn('Green'), '#30d158'], [tn('Teal'), '#40c8e0'],
  [tn('Blue'), '#0a84ff'], [tn('Indigo'), '#5e5ce6'], [tn('Purple'), '#bf5af2'], [tn('Pink'), '#ff375f'], [tn('Graphite'), '#8e8e93']];
const TINT_DEFAULT = 'Indigo';
const APPS_MS = 60000; /* how long a look at the TV's apps is good for */
const STREMIO_ORIGIN = 'tv.stremioorigin.app'; /* it plays Stremio's titles; paired with Home+, from their start too (stremio-origin.js) */

// Other apps for Jellyfin and Plex, whose names don't say so (the launcher's CLIENTS: util.c)
const CLIENTS = { 'org.litefin.app': 'jellyfin', 'org.moonfin.webos': 'jellyfin', 'com.breezyfin.app': 'jellyfin', 'com.ocenfin.app': 'jellyfin',
  'com.beb.plxnative': 'plex' };

// the sign-in an app's Top Shelf uses, as the launcher works it out (util.c: media_source; YouTube's by its id, settings.c)
function source(app) {
  const name = `${app.id} ${app.title}`.toLowerCase();
  if (CLIENTS[app.id]) return CLIENTS[app.id];
  if (app.id === 'youtube.leanback.v4') return 'youtube'; /* (your subscriptions, in its Top Shelf) */
  return name.includes('stremio') ? 'stremio' : name.includes('jellyfin') ? 'jellyfin' : name.includes('plex') || app.id === 'cdp-30' ? 'plex' : name.includes('emby') ? 'emby' : '';
}

// the choice after cur (or, dir -1, before it), going round; one not on the list counts as past its end
function along(list, cur, dir) {
  const i = list.indexOf(cur);
  return list[((i < 0 ? list.length : i) + (dir < 0 ? list.length - 1 : 1)) % list.length];
}

const minutes = (v, dflt) => (v < 0 ? tr('Never') : tr('%d min', v > 0 ? v : dflt));

module.exports = function createSettings({ log, readConfig, setPrefs, home, setHome, apps, tvApps, accounts, version, elevated, updates,
  language = () => ({ languages: [] }) }) { /* (/api/language's answer: English alone, without) */
  const step = (id, label, value, desc, set) => ({ id, kind: 'step', label, value, desc, set });
  const inHome = (id, label, value, desc, page) => ({ id, kind: 'home', label, value, desc, page });
  // a pref that's on or off
  const onOff = (id, label, on, desc, key) => step(id, label, on ? tr('On') : tr('Off'), desc, () => setPrefs({ [key]: !on }));

  function remote(h) {
    const on = h.mode !== 'off', chooser = h.mode === 'chooser', rows = [];
    if (chooser) { /* Home Chooser sets what the Home button opens: OK asks it to use Home+ (a check: nothing to step through) */
      rows.push({ id: 'homeButton', kind: 'check', label: tr('Home Button'), value: 'Home Chooser', desc: tr('Home Chooser sets what it opens. OK asks it to use Home+.'),
        on: false, closes: true, set: () => setHome({ chooser: true }) });
    } else {
      rows.push(step('homeButton', tr('Home Button'), on ? tr('Opens Home+') : tr('Opens LG Home'), tr('Home+ in place of LG’s home screen, after apps too.'),
        () => setHome({ mode: on ? 'off' : h.noFlashAvailable ? 'redirect' : 'watch', asked: true })));
      rows.push(step('defaultHome', tr('Default Home App'), h.defaultHomeEnabled ? 'Home+' : tr('LG Home'),
        h.defaultHomeAvailable ? tr('Home+ as the TV’s default Home app. LG Home stays available.') : h.defaultHomeReason || tr('Default Home+ isn’t available on this TV.'),
        () => {
          if (!h.defaultHomeEnabled && !h.defaultHomeAvailable) throw new Error(h.defaultHomeReason || tn('Default Home+ isn’t available on this TV.'));
          return setHome({ defaultHome: !h.defaultHomeEnabled });
        }));
      rows.push(step('startupHome', tr('Open Home+ at Startup'), h.startupEnabled ? tr('On') : tr('Off'),
        tr('Open Home+ after the TV starts. Off leaves startup to the TV.'),
        () => setHome({ startupEnabled: !h.startupEnabled })));
      if (on && h.noFlashAvailable && !h.defaultHomeEnabled) {
        rows.push(step('noFlash', tr('No Flash'), h.noFlashActive ? tr('On') : tr('Off'), tr('LG’s home screen never shows, not even for a moment.'),
          () => setHome({ mode: h.mode === 'watch' ? 'redirect' : 'watch' })));
      }
    }
    if (h.settingsKey.available) { /* Home+'s key filter or LG Input Hook catches the keys */
      rows.push(step('settingsButton', tr('Settings Button'), h.settingsKey.on ? tr('Control Center') : tr('LG Quick Settings'), tr('The Control Center, over other apps too.'),
        () => setHome({ settingsKey: !h.settingsKey.on })));
      rows.push(step('inputButton', tr('Input Button'), h.inputKey.on ? tr('Home+ Inputs') : tr('LG Input Picker'), tr('The Control Center’s inputs, over other apps too.'),
        () => setHome({ inputKey: !h.inputKey.on })));
    }
    const body = h.settingsKey.available ? ''
      : chooser ? tr('LG Input Hook from Homebrew Channel lets the Settings and\nInput buttons open Home+’s Control Center (see the README).')
        : !h.noFlashAvailable ? tr('On this TV, LG Input Hook from Homebrew Channel opens Home+\nwithout LG’s home screen showing first (see the README).') : '';
    return { rows, body };
  }

  function display(p) {
    const dim = p.dimMinutes || DIM_DEFAULT, off = p.offMinutes || OFF_DEFAULT;
    const details = DETAILS.find(([id]) => id === p.topShelfDetails) || DETAILS[2];
    return { rows: [
      step('dimAfter', tr('Dim After'), minutes(p.dimMinutes, DIM_DEFAULT), tr('With no key pressed, all but the focused tile dims.'),
        (dir) => setPrefs({ dimMinutes: along(DIM, dim, dir) })),
      step('offAfter', tr('Turn Off After'), minutes(p.offMinutes, OFF_DEFAULT), tr('Then the screen fades to black. A key wakes it.'),
        (dir) => setPrefs({ offMinutes: along(OFF, off, dir) })),
      onOff('pixelShift', tr('Pixel Shift'), p.pixelShift !== false, tr('The picture moves a pixel every minute.'), 'pixelShift'),
      onOff('calmColours', tr('Calm Colours'), p.calmColours !== false, tr('Dark app backgrounds, so ambient lights stay calm.'), 'calmColours'),
      step('topShelf', tr('Top Shelf'), p.shelfTurns === false ? tr('Stays Still') : tr('Turns Pages'), tr('A new title every 10 seconds, or only when you ask.'),
        () => setPrefs({ shelfTurns: p.shelfTurns === false })),
      step('topShelfDetails', tr('Top Shelf Details'), tr(details[1]), tr('Off: open hint. Compact: genre and rating. Full: synopsis.'),
        (dir) => setPrefs({ topShelfDetails: along(DETAILS.map(([id]) => id), details[0], dir) }))
    ] };
  }

  function tiles(p) {
    const look = LOOKS.find(([id]) => id === p.iconLook) || LOOKS[0];
    const on = TINTS.findIndex(([name]) => name.toLowerCase() === String(p.iconTint || '').toLowerCase());
    const tint = on < 0 ? TINTS.findIndex(([name]) => name === TINT_DEFAULT) : on;
    const rows = LOOKS.map(([id, label, desc]) => ({ id: `look-${id}`, kind: 'check', label: tr(label), desc: tr(desc), on: id === look[0], set: () => setPrefs({ iconLook: id }) }));
    if (look[0] === 'tinted') {
      rows.push({ id: 'tint', kind: 'tint', label: tr(TINTS[tint][0]), desc: tr('Left and Right pick another colour.'),
        colours: TINTS.map((t) => t[1]), on: tint,
        set: (dir) => { /* Left and Right stop at the ends; OK goes round, as it does in Home+ */
          const to = TINTS[dir === 'next' ? (tint + 1) % TINTS.length : Math.max(0, Math.min(TINTS.length - 1, tint + dir))];
          return setPrefs({ iconTint: to[0] });
        } });
    }
    return { rows };
  }

  // Language, with a language besides English: Automatic and what it gives, or the one picked. Its list is Home+'s: the
  // row opens Home+ on General.
  function languageRow() {
    const l = language(), name = (t) => (l.languages.find((x) => x.tag === t) || { name: 'English' }).name;
    if (l.languages.length < 2) return null;
    return l.choice === 'auto'
      ? inHome('language', tr('Language'), tr('Automatic'), tr('Follows the TV’s language. Now: %s.', name(l.language)), 'general')
      : inHome('language', tr('Language'), name(l.choice), tr('Home+ stays in this language, whatever the TV’s is.'), 'general');
  }

  function general(p, hidden, lang) {
    const rows = (lang ? [lang] : []).concat([
      step('sounds', tr('Sounds'), p.sounds === false ? tr('Off') : tr('On'), tr('A soft tick when focus moves.'), () => setPrefs({ sounds: p.sounds === false })),
      step('clock', tr('Clock'), p.clock24 ? tr('24-Hour') : tr('12-Hour'), tr('The clock at the top right.'), () => setPrefs({ clock24: !p.clock24 }))
    ]);
    if (hidden) rows.push(inHome('hidden', tr('Hidden Apps'), String(hidden), tr('Apps you’ve hidden, to show them again.'), 'general'));
    return { rows };
  }

  function signIns(a, installed) {
    const rows = [], has = (src) => a[src].connected || installed.has(src);
    if (has('stremio')) {
      rows.push(inHome('stremio', 'Stremio', a.stremio.connected ? tr('Signed In') : tr('Not Signed In'), tr('What you’re partway through, with your Trakt progress.'), 'accounts'));
    }
    const so = a.stremioOrigin || {};
    if (so.paired || installed.has('stremio-origin')) {
      rows.push(inHome('stremioOrigin', 'Stremio Origin', so.paired ? tr('Paired') : tr('Not Paired'), tr('Play From Beginning, on a title in its Top Shelf.'), 'accounts'));
    }
    rows.push(inHome('trakt', 'Trakt', a.trakt.connected ? tr('Connected') : a.trakt.configured ? tr('Not Connected') : tr('Not Set Up'), tr('Paused playback, in Stremio’s Top Shelf.'), 'accounts'));
    for (const [src, label] of [['jellyfin', 'Jellyfin'], ['plex', 'Plex'], ['emby', 'Emby']]) {
      if (has(src)) rows.push(inHome(src, label, a[src].connected ? tr('Connected') : tr('Not Connected'), tr('What you’re partway through on your server.'), 'accounts'));
    }
    const yt = a.youtube || {};
    if (yt.connected || installed.has('youtube')) {
      rows.push(inHome('youtube', 'YouTube', yt.connected ? tr('Connected') : yt.configured ? tr('Not Connected') : tr('Not Set Up'),
        tr('New videos from your subscriptions, in YouTube’s Top Shelf.'), 'accounts'));
    }
    rows.push(inHome('tmdb', 'TMDB', a.tmdb.configured ? tr('Set Up') : tr('Not Set Up'), tr('What’s popular on your streaming apps.'), 'accounts'));
    return { rows, body: tr('Each app’s Continue Watching, or what’s popular on it,\nshows when you focus it in the top row.') };
  }

  const about = () => ({
    rows: (updates ? [
      inHome('checkUpdates', tr('Check for Updates'), `Home+ ${version}`, tr('Check for a newer Home+ release.'), 'updates'),
      step('automaticUpdates', tr('Automatic Update Checks'), updates.state().automatic ? tr('On') : tr('Off'),
        tr('Check daily. Updates are installed in the Homebrew Channel.'), () => updates.act({ action: 'automatic', enabled: !updates.state().automatic }))
    ] : []).concat([ /* (a QR code each, and the notices: sheets of Home+'s own) */
      inHome('github', tr('Home+ on GitHub'), '', tr('The guide, the source and new releases, on your phone.'), 'about'),
      inHome('report', tr('Compatibility Report'), '', tr('Say how Home+ runs on this TV, from your phone.'), 'about'),
      inHome('acknowledgements', tr('Acknowledgements'), '', tr('Notices for the services Home+ works with.'), 'about'),
      Object.assign(inHome('remove', tr('Remove Home+'), '', tr('Undoes everything Home+ set up, then uninstalls it.'), 'about'), { destructive: true })
    ]),
    body: `${elevated() ? tr('Home+ %s, set up with Homebrew Channel', version) : tr('Home+ %s, not set up yet', version)}\n${
      tr('MIT licence · github.com/pbalazaar/home-plus')}`
  });

  // The TV's apps, for Accounts and TV Settings: they don't change while a panel's open, and each key press
  // reads the pages twice, so webOS's long list isn't asked for each time. TV Settings' names come in the
  // language they were asked in: another language asks again
  let known = null, knownAt = 0, knownIn = '';
  async function theApps() {
    if (!known || knownIn !== tag() || Date.now() - knownAt > APPS_MS) {
      knownIn = tag();
      const [all, tv] = await Promise.all([apps(), tvApps()]);
      known = { installed: new Set(all.map(source).concat(all.some((x) => x.id === STREMIO_ORIGIN) ? ['stremio-origin'] : [])), tv };
      knownAt = Date.now();
    }
    return known;
  }

  // Settings' pages, as the launcher lists them, those this TV has a use for
  async function pages() {
    const cfg = readConfig(), p = cfg.prefs || {};
    const [h, { installed, tv }] = await Promise.all([home(), theApps()]);
    const list = [
      Object.assign({ id: 'remote', name: tr('Remote'), about: tr('What the Home, Settings and Input buttons open.'), icon: 'remote' }, remote(h)),
      Object.assign({ id: 'display', name: tr('Display & OLED'), about: tr('Looking after the screen while Home+ is on it.'), icon: 'brightness' }, display(p)),
      Object.assign({ id: 'tiles', name: tr('App Tiles'), about: tr('How every app’s tile looks.'), icon: 'tiles' }, tiles(p))
    ];
    if (h.settingsKey.available && h.piccap) {
      list.push({ id: 'controlCenter', name: tr('Control Center'), about: tr('The Control Center over other apps.'), icon: 'controls',
        rows: [onOff('blurVideo', tr('Blur Over Video'), !!p.ccBlurVideo, tr('Pauses PicCap while the Control Center is open.'), 'ccBlurVideo')],
        body: tr('Over other apps, the Control Center’s glass blurs what’s behind it.\nThe TV captures video for one app at a time, and PicCap has it:\n' +
          'Blur Over Video pauses PicCap while the Control Center is open,\nso its glass can blur the video too.') });
    }
    const lang = languageRow();
    list.push(Object.assign({ id: 'general', name: tr('General'), icon: 'settings',
      about: lang ? tr('Language, sounds, the clock and hidden apps.') : tr('Sounds, the clock and hidden apps.') },
    general(p, ((cfg.layout || {}).hidden || []).length, lang)));
    list.push({ id: 'accessibility', name: tr('Accessibility'), about: tr('Less motion, and less see-through glass.'), icon: 'access', rows: [
      onOff('reduceMotion', tr('Reduce Motion'), !!p.reduceMotion, tr('Menus appear in place, without growing or sliding.'), 'reduceMotion'),
      onOff('reduceTransparency', tr('Reduce Transparency'), !!p.reduceTransparency, tr('Glass is less see-through, so text stands out.'), 'reduceTransparency')
    ] });
    list.push(Object.assign({ id: 'accounts', name: tr('Accounts'), about: tr('Continue Watching, and what’s popular on your apps.'), icon: 'person' },
      signIns(accounts(), installed)));
    if (tv.length) {
      list.push({ id: 'tv', name: tr('TV Settings'), about: tr('LG’s own settings.'), icon: 'tv',
        rows: tv.map((t) => ({ id: `tv-${t.id}`, kind: 'app', label: t.label, value: '', desc: '', app: t.id })) });
    }
    list.push(Object.assign({ id: 'about', name: tr('About'), about: tr('Home+ itself, and removing it.'), icon: 'info' }, about()));
    return list;
  }

  async function state() {
    return { returnValue: true, pages: await pages(), prefs: readConfig().prefs || {} };
  }

  // changes a row, from how things stand now (the panel asks for one at a time, for that)
  async function act(id, dir) {
    const row = [].concat(...(await pages()).map((p) => p.rows)).find((r) => r.id === id);
    if (!row || !row.set) throw new Error(`not a setting: ${id}`);
    await row.set(dir);
    log('settings:', id);
  }

  return { state, act };
};
