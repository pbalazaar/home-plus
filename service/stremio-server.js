/* Stremio's streaming server is a webOS service of its own (io.strem.tv.server), and it keeps running
 * after Stremio closes: ~30 MB that webOS's memory manager never takes back, since it closes apps, not
 * services. Once Stremio has closed and stayed closed for a moment, this stops the server; Stremio
 * starts it again when it opens. Deleting this file and its lines in service.js removes it.
 */
'use strict';

const fs = require('fs');
const path = require('path');

const APP = 'io.strem.tv';
const SERVER = 'io.strem.tv.server';
const PROC = process.env.HOMEPLUS_PROC || '/proc';
// Stremio opened again within this long (a quick restart) keeps its server
const GRACE_MS = Number(process.env.HOMEPLUS_STREMIO_GRACE_MS) || 10000;

module.exports = function createStremioServer({ luna, log, kill = process.kill }) {
  let timer = null;
  let heard = 0; /* how often Stremio has been heard from (a life event, a check asked for): a check from before the
                  * last time is over, even one that's waiting for SAM's answer */

  /* the server's processes: Node with the service's id for its title (its command line). A process's
   * name (comm: Node sets it to the title's first 15 characters) is read first, and the command line only
   * of one with that name, or plain node's: reading a command line can wait on its process, a name can't */
  function pids() {
    let names = [];
    try { names = fs.readdirSync(PROC); } catch (e) { return []; }
    return names.filter((name) => {
      if (!/^\d+$/.test(name)) return false;
      try {
        const comm = fs.readFileSync(path.join(PROC, name, 'comm'), 'latin1').trim();
        if (comm !== SERVER.slice(0, 15) && comm !== 'node') return false;
        return fs.readFileSync(path.join(PROC, name, 'cmdline'), 'latin1').split('\0')[0].trim() === SERVER;
      } catch (e) {
        return false; /* (it ended meanwhile) */
      }
    }).map(Number);
  }

  /* is Stremio running, in front or not? null when SAM doesn't say */
  async function stremioRunning() {
    const r = await luna('luna://com.webos.applicationManager/running', {});
    if (!r || r.returnValue === false || !Array.isArray(r.running)) return null;
    return r.running.some((a) => a.id === APP);
  }

  async function stop(why) {
    const asked = heard;
    timer = null;
    if ((await stremioRunning()) !== false) return;
    if (heard !== asked) return; /* Stremio was heard from while SAM answered (opening again): that answer is from before */
    for (const pid of pids()) {
      try {
        kill(pid, 'SIGTERM');
        log(`stremio: stopped its server, pid ${pid} (${why})`);
      } catch (e) {
        log(`stremio: couldn't stop its server, pid ${pid}: ${e.message}`);
      }
    }
  }

  const later = (why) => {
    heard++;
    clearTimeout(timer);
    timer = setTimeout(() => stop(why).catch((e) => log('stremio: server check failed', e.message)), GRACE_MS);
  };

  return {
    /* an app life event (getAppLifeEvents): Stremio closed, or is on its way again */
    onLife(appId, event) {
      if (appId !== APP) return;
      heard++;
      clearTimeout(timer);
      timer = null;
      if (event === 'close' || event === 'stop') later('Stremio closed');
    },
    /* app life events are (again) being heard: a server Stremio left meanwhile (before the service started, an
     * update restarting it, or the events' subscription renewed) */
    check() {
      later("Stremio isn't open");
    }
  };
};
