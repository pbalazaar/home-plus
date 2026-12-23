/* For the tests of an answer that comes late (after a sign-out, another sign-in, a setting saved meanwhile):
 * a place where a stand-in server holds its answer back until the test has done what comes in between. */
'use strict';

/* gate(path): the stand-in's route does `await g.at(url.pathname)` before it answers, and a request to path then
 * waits there. g.reached resolves once one is waiting; g.open() lets it be answered (and those after it). */
function gate(path) {
  let arrive, open;
  const held = new Promise((resolve) => { open = resolve; });
  return {
    reached: new Promise((resolve) => { arrive = resolve; }),
    open: () => open(),
    at(p) {
      if (p !== path) return undefined;
      arrive();
      return held;
    }
  };
}

module.exports = { gate };
