/* Home+'s start-ups, kept across restarts of the TV: a restart empties /tmp, where the service logs, and the
 * boot script's log is of the last start-up only. One line when the boot script starts and one when it's done
 * (init.d/50-homeplus writes those), and one when the service starts, in homeplus-boots.log beside the boot
 * script's log: "<UTC time> boot <boot id> up <seconds>s: <what>", the last few hundred.
 *
 * So a start-up where the Home button stayed LG's can be told apart afterwards. Homebrew Channel skips
 * the scripts in its init.d (Home+'s, LG Input Hook's, ...) at a start-up after one that didn't finish:
 * a crash, or the TV turned off within a minute or so of being turned on. That's its failsafe mode,
 * and the service, started then by opening Home+, says the boot script didn't run.
 */
'use strict';

const fs = require('fs');

module.exports = function bootHistory(options) {
  const { file, log, write } = options; /* write(file, text): whole or not at all (for the trim) */
  const bootIdFile = options.bootIdFile || '/proc/sys/kernel/random/boot_id';
  const uptimeFile = options.uptimeFile || '/proc/uptime';
  const keep = options.keep || 400; /* lines: three a start-up, so months of them */
  const graceS = options.graceS || 180; /* Homebrew Channel has run init.d by then (the C3: ~50 s in) */
  const later = options.setTimeout || setTimeout;

  const read = (f) => { try { return fs.readFileSync(f, 'utf8'); } catch (e) { return null; } };
  const bootId = () => (read(bootIdFile) || '').trim().slice(0, 8) || '?';
  const uptime = () => {
    const s = parseFloat(read(uptimeFile));
    return isFinite(s) ? Math.floor(s) : null;
  };
  const lines = () => (read(file) || '').split('\n').filter(Boolean);

  function note(what) {
    const up = uptime();
    const at = new Date().toISOString().replace(/\.\d+Z$/, 'Z');
    try {
      fs.appendFileSync(file, `${at} boot ${bootId()} up ${up === null ? '?' : up}s: ${what}\n`);
      const all = lines(); /* (now and then, not each time: the boot script adds to it too) */
      if (all.length > keep + keep / 4) write(file, all.slice(-keep).join('\n') + '\n');
    } catch (e) { log('start-up history:', e.message); }
  }

  // whether the boot script started in this start-up of the TV
  function bootScriptRan() {
    const id = ` boot ${bootId()} `;
    return lines().some((l) => l.indexOf(id) > 0 && / boot script started$/.test(l));
  }

  function start(version) {
    const up = uptime(), known = up !== null && bootId() !== '?'; /* (no /proc: not a TV) */
    const ran = !known || bootScriptRan();
    note(`service ${version} started` + (ran ? '' : ' with no boot script in this start-up yet'));
    if (ran) return;
    const check = () => {
      if (bootScriptRan()) return; /* (late: the start-up was slow, not skipped) */
      const why = 'Home+\'s boot script didn\'t run in this start-up: Homebrew Channel skips its init.d after ' +
        'a start-up that didn\'t finish (its failsafe mode)';
      log(why);
      note(why);
    };
    if (up >= graceS) return check();
    const timer = later(check, (graceS - up) * 1000);
    if (timer && timer.unref) timer.unref(); /* (it's no reason to keep a stopping service up) */
  }

  return { file, note, start, bootScriptRan };
};
