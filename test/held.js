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

/* The 3 s between two looks at a sign-in's code, cut to 10 ms for the test t */
function quickPolls(t) {
  const real = global.setTimeout;
  t.mock.method(global, 'setTimeout', (fn, ms, ...args) => real(fn, ms === 3000 ? 10 : ms, ...args));
}

/* The clock, which the test t can move ahead: c.ahead(ms) */
function clock(t) {
  const real = Date.now;
  let moved = 0;
  t.mock.method(Date, 'now', () => real() + moved);
  return { ahead(ms) { moved += ms; } };
}

module.exports = { gate, quickPolls, clock };
