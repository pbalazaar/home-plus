/* Emby: Continue Watching from your own server (its list, its titles and its address: media-server.js).
 *
 * Emby has no Quick Connect: you sign in with your user name and password, typed on a phone (keys.js's page).
 * The password is in the one request that gets a token for it, and nowhere else: it isn't kept, logged or sent
 * back to the phone, and a redirect isn't followed, so it goes only to the address on that page.
 */
'use strict';

const { problem } = require('./lang');
const { requestJSON } = require('./net');
const createMediaServer = require('./media-server');
const { URL } = require('url');

module.exports = function createEmby({ readConfig, writeConfig, log, version }) {
  const server = createMediaServer({
    id: 'emby', name: 'Emby', api: '/emby',
    resumeRoutes: (userId) => [`/Users/${userId}/Items/Resume?`],
    readConfig, writeConfig, log, version
  });
  const { items, status } = server;

  // A server's address as it may have been copied from the browser Emby is open in: up to where Emby's own paths begin.
  function base(typed) {
    const { protocol, host, pathname } = new URL(server.address(typed));
    const folders = pathname.split('/').filter(Boolean);
    const web = folders.map((f) => f.toLowerCase()).lastIndexOf('web');
    if (web >= 0) folders.length = web;
    if (folders.length && folders[folders.length - 1].toLowerCase() === 'emby') folders.pop();
    return [`${protocol}//${host}`].concat(folders).join('/');
  }

  // Signs in, or throws what to say went wrong. The sign-in there was stays then, and when stillWanted() is false by
  // the time the server answers.
  async function signIn({ url, user, password }, stillWanted = () => true) {
    const at = base(url);
    if (!user) throw problem('Wrong user name or password'); /* (Emby's answer would be 400: the password isn't sent for that) */
    let r;
    try {
      r = await requestJSON('POST', `${at}/emby/Users/AuthenticateByName`, { headers: server.auth(), body: { Username: user, Pw: password } });
    } catch (e) {
      log('emby: sign-in failed:', e.message);
      throw problem('Home+ couldn’t reach that server');
    }
    const token = r.json && r.json.AccessToken, who = (r.json && r.json.User) || {};
    if (r.status === 200 && token && who.Id) {
      if (stillWanted()) {
        server.remember({ url: at, name: 'Emby', userId: who.Id, user: who.Name || user, token });
        server.setServer(at); /* (to suggest next time) */
      }
      return status();
    }
    log('emby: sign-in failed:', r.status);
    if (r.status === 401 || r.status === 403) throw problem('Wrong user name or password');
    if (r.status === 404 || r.status === 200) throw problem('That doesn’t look like an Emby server');
    throw problem('Home+ couldn’t sign in there (%d)', r.status);
  }

  // The address to start from: the last one signed in at, else a server's on the network, if there's one.
  async function suggest() {
    const last = status().serverUrl;
    if (last) return last;
    const found = await server.discover();
    log('emby: found', found.length, 'server(s)');
    return found.length ? found[0].url : '';
  }

  async function disconnect() {
    await server.signOut();
    return status();
  }

  return { status, signIn, suggest, disconnect, items };
};
