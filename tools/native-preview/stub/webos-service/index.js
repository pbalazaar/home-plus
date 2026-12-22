// Minimal stand-in for webOS's webos-service module (preview harness only).
const { EventEmitter } = require('events');
// tests: the scripted answers of the subscriptions the service is making in one go (see subscribe)
let together = null;
function startTogether() { // in the order they're due, each its ms from now, however long setting them takes
  const answers = together.sort((a, b) => a.ms - b.ms || a.n - b.n), at = Date.now();
  together = null;
  for (const { ms, uri, sub, payload } of answers) {
    setTimeout(() => {
      if (process.env.HOMEPLUS_PREVIEW_LUNA_LOG) {
        require('fs').appendFileSync(process.env.HOMEPLUS_PREVIEW_LUNA_LOG, JSON.stringify({ uri, said: payload, t: Date.now() }) + '\n');
      }
      sub.emit('response', { payload });
    }, Math.max(0, at + ms - Date.now()));
  }
}
let stubAudioGuidance = process.env.HOMEPLUS_PREVIEW_AUDIO_GUIDANCE || '';
module.exports = class Service {
  constructor() { this.activityManager = { create() {} }; }
  register(method, handler) {
    // Exercise an inbound Luna method through its real service/callers wrapper, without a bus.
    if (method !== process.env.HOMEPLUS_PREVIEW_LUNA_METHOD) return;
    const fs = require('fs'), file = process.env.HOMEPLUS_PREVIEW_LUNA_REQUEST;
    setInterval(() => {
      let payload;
      try { payload = JSON.parse(fs.readFileSync(file, 'utf8')); } catch (e) { return; }
      fs.unlinkSync(file);
      handler({ sender: 'com.webos.lunasend-' + process.pid, payload, respond: (response) => {
        fs.writeFileSync(file + '.response.tmp', JSON.stringify(response));
        fs.renameSync(file + '.response.tmp', file + '.response');
      } });
    }, 25).unref();
  }
  subscribe(uri, params) { // the app in front: HOMEPLUS_PREVIEW_FOREGROUND, once the service asks
    const sub = new EventEmitter();
    const app = process.env.HOMEPLUS_PREVIEW_FOREGROUND;
    const sysui = uri.startsWith('luna://com.webos.service.systemUIManager/'); // (LG's system UIs on screen, not the app in front)
    if (!sysui && uri.endsWith('/getForegroundAppInfo')) this.front = sub;
    if (!sysui && app && uri.endsWith('/getForegroundAppInfo')) setImmediate(() => sub.emit('response', { payload: { appId: app } }));
    if (uri.endsWith('/getSystemSettings') && params && Array.isArray(params.keys) && params.keys.includes('audioGuidance')) {
      this.audioGuidanceSub = sub;
      if (stubAudioGuidance) {
        setImmediate(() => sub.emit('response', { payload: { returnValue: true, settings: { audioGuidance: stubAudioGuidance } } }));
      }
      return sub;
    }
    // tests: HOMEPLUS_PREVIEW_SUBSCRIPTIONS, what subscriptions say and when: {"<method>": [[ms, payload], ...]}, the
    // ms from when the service subscribed (each is in HOMEPLUS_PREVIEW_LUNA_LOG too, as it comes); the system UI
    // manager's are "systemUIManager/<method>". Subscriptions it makes in one go (its watches at start-up) count from
    // when it has made them all, so a busy machine pausing it between two can't change which of their answers comes first.
    const method = uri.slice(uri.lastIndexOf('/') + 1);
    const script = JSON.parse(process.env.HOMEPLUS_PREVIEW_SUBSCRIPTIONS || '{}')[sysui ? 'systemUIManager/' + method : method] || [];
    if (script.length && !together) {
      together = [];
      process.nextTick(startTogether);
    }
    for (const [ms, payload] of script) together.push({ ms, uri, sub, payload, n: together.length });
    // the TV's settings (its menu language): what the harness's stand-in TV says, once, unless a test scripts them
    if (!script.length && uri.endsWith('/getSystemSettings') && global.__stubLuna) {
      setImmediate(() => Promise.resolve(global.__stubLuna(uri, params || {})).then((payload) => { if (payload) sub.emit('response', { payload }); }));
    }
    return sub;
  }
  call(uri, params, cb) {
    if (process.env.HOMEPLUS_PREVIEW_LUNA_LOG) { // tests: every call, one JSON line each
      require('fs').appendFileSync(process.env.HOMEPLUS_PREVIEW_LUNA_LOG, JSON.stringify({ uri, params, t: Date.now() }) + '\n');
    }
    // tests: services that never answer, the calls to them matching this regular expression
    if (process.env.HOMEPLUS_PREVIEW_LUNA_SILENT && new RegExp(process.env.HOMEPLUS_PREVIEW_LUNA_SILENT).test(uri)) return;
    // tests: services that refuse at once, the calls to them matching this regular expression
    if (process.env.HOMEPLUS_PREVIEW_LUNA_REFUSED && new RegExp(process.env.HOMEPLUS_PREVIEW_LUNA_REFUSED).test(uri))
      return cb({ payload: { returnValue: false, errorText: 'refused' } });
    // tests: services that answer late, "<regular expression>=<ms>" (HOMEPLUS_PREVIEW_LUNA_SLOW)
    const slow = /^(.*)=(\d+)$/.exec(process.env.HOMEPLUS_PREVIEW_LUNA_SLOW || '');
    if (slow && new RegExp(slow[1]).test(uri)) { const real = cb; cb = (m) => setTimeout(() => real(m), Number(slow[2])); }
    if (uri.endsWith('/setSystemSettings') && params && params.category === 'option' &&
        params.settings && typeof params.settings.audioGuidance === 'string') {
      if (process.env.HOMEPLUS_PREVIEW_AUDIO_GUIDANCE_FAIL)
        return cb({ payload: { returnValue: false, errorText: 'refused' } });
      stubAudioGuidance = params.settings.audioGuidance;
      if (this.audioGuidanceSub) {
        const val = stubAudioGuidance;
        setImmediate(() => this.audioGuidanceSub.emit('response', { payload: { returnValue: true, settings: { audioGuidance: val } } }));
      }
      return cb({ payload: { returnValue: true } });
    }
    if (uri === 'luna://com.webos.service.tts/speak' && (process.env.HOMEPLUS_PREVIEW_TTS_OFF || stubAudioGuidance === 'off'))
      return cb({ payload: { returnValue: false, errorCode: '8101', errorText: 'Audio Guidance is off' } });
    const home = global.__stubHomeCall && global.__stubHomeCall(uri, params, this);
    if (home && typeof home.then === 'function') return void home.then((payload) => cb({ payload }));
    if (home) return cb({ payload: home });
    if (uri.endsWith('/launch')) {
      // tests: HOMEPLUS_PREVIEW_LAUNCH_REFUSED, an app that won't open; HOMEPLUS_PREVIEW_LAUNCH_FRONT, an app that
      // opens comes to the front (a test can leave one by opening another)
      if (params.id && params.id === process.env.HOMEPLUS_PREVIEW_LAUNCH_REFUSED) return cb({ payload: { returnValue: false, errorText: 'refused' } });
      if (process.env.HOMEPLUS_PREVIEW_LAUNCH_FRONT && this.front) setImmediate(() => this.front.emit('response', { payload: { appId: params.id } }));
      return cb({ payload: { returnValue: true } });
    }
    const fake = global.__stubLuna && global.__stubLuna(uri, params); // the harness's stand-in TV
    if (fake && typeof fake.then === 'function') return void fake.then((payload) => cb({ payload })); // (later, or never)
    if (fake) return cb({ payload: fake });
    cb({ payload: { returnValue: true, apps: global.__stubApps || [] } });
  }
};
