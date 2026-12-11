# Emby in the Top Shelf

Approved by the owner in conversation on 2026-12-11:
- people sign in with their Emby user name and password, typed on a phone, on a page of Home+'s;
- OK on a title opens the Emby app and names the title, as it does for Plex;
- what Jellyfin and Emby have in common moves into one module.

## Goal

What you're partway through on an Emby server, in the Emby app's Top Shelf, as Jellyfin's and Plex's are in
theirs. Issue 99 asked for it: its reporter tried Jellyfin's sign-in with an Emby server, which wasn't found.

**Not doing:**
- Emby Connect's code (emby.media/pin). Home+ would never see a password, but it works only for someone whose
  server is linked to an Emby Connect account, it needs Emby's cloud, and Emby doesn't document its calls.
- An API key. Only the server's admin can make one, and it belongs to no user, so whose titles to show would
  have to be picked as well.
- Playing the title from Home+, as OK on a Jellyfin card does. Emby's server takes the same command, but Home+
  would have to know which of the server's sessions is this TV's, by the name Emby's app gives itself, and
  nobody here has seen it. A wrong guess would start the title on another screen.
- A list of servers to pick from when several answer: the address can be changed on the phone.

## What was found

- **Why it isn't found.** Home+ asks the network "who is JellyfinServer?" (UDP 7359). An Emby server answers
  "who is EmbyServer?", on the same port. Given its address by hand, Jellyfin's sign-in would fail all the
  same: Emby has no Quick Connect.
- **The rest is one API.** Jellyfin began as Emby's code: a title's fields, its pictures, `/Shows/NextUp`,
  `/Sessions/Logout` and the `X-Emby-Authorization` header are the same in both. Emby documents its routes under
  `/emby`, and lists what you're partway through at `/Users/{UserId}/Items/Resume`, which Home+ already asks old
  Jellyfin servers for.
- **Emby takes the password as it is.** `POST /Users/AuthenticateByName` takes `{"Username", "Pw"}`, the password
  in plain text, and answers with a token for every request after it. Emby's own client sends the same.
- **Anything on the network can answer that question.** The address it brings is a suggestion, and the password
  would follow it: so it's on the phone's page, above the password, to be read and changed.

## Design

### Signing in

Settings → Accounts → Emby, Sign In to Emby (hold OK on the app) and the welcome steps' Continue Watching each
open a sheet, "Connect Emby", with a QR code. It's the keys page (`service/keys.js`), opened for Emby
(`POST /api/keys/open {"for": "emby"}`). As before, it's on the local network at a path no one can guess, until
it's used, the sheet's Cancel or Back, or ten minutes.

Opened for Emby, the page has Emby's form alone: the server's address, a user name, a password. The address is
the last one signed in at, else the one a server on the network answers with; it's looked for as the page opens,
so it's there by the time the code has been scanned.

Sending the form signs in at once (`signIn()` in `service/emby.js`):
- **It didn't work** (a wrong password, no answer, not an Emby server): the page says which, and stays, with the
  address and the name as they were and the password empty.
- **It worked:** the page says so and closes. The launcher hears of it (the `keys` event), says "Emby connected",
  and loads the row.
- **The TV closed the page first** (Cancel or Back while a slow server had yet to answer), or opened it for the
  keys: the sign-in isn't kept, and the launcher isn't told, as it would take that for the page it shows now.

Home+ keeps the server's address, the user's id and name, and the token (`emby` in config.json). The password is
held for that one request: it isn't saved or logged, and it isn't sent back to the phone. A redirect isn't
followed, so it goes to the address on the page and nowhere else.

Emby turning the token down later signs Home+ out, and signing out in Settings ends the session on the server, as
with Jellyfin.

### The row

What you're partway through, then the next episodes of the shows you're watching, as Jellyfin's: the same cards,
kept for a minute, and the last list stays through an outage. The pictures' addresses carry the token, so they go
through the service's image proxy.

### The launcher, and Settings over other apps

A fourth media source, `SRC_EMBY`: an app with "emby" in its id or its name (Homebrew Channel lists no Emby app
by another name). It gets what Jellyfin and Plex have by looping over the sources: the row in Accounts and in the
welcome steps, Sign In in the app's options, "Connect Emby in Settings → Accounts to see Continue Watching". Its
sign-in opens the phone's page where theirs ask for a code. Settings over other apps shows its row too
(`service/settings.js`).

About's notice names Emby among those Home+ isn't affiliated with.

### The service's modules

- `service/media-server.js`, new: what a Jellyfin and an Emby server share. Finding one on the network, the
  account in config.json, requests, a title's card, the list, signing out.
- `service/jellyfin.js`: what's Jellyfin's own. Quick Connect, and playing a title in its app. Its tests stay as
  they are.
- `service/emby.js`, new: signing in with a password.

## Words

The new texts go in all fifteen languages as draft translations. "Emby" is a name, the same in each.

The README says that no password is typed on the TV. That stays true, and it will say what's different here: Emby's
is typed on your phone, and crosses your network unencrypted to the TV (and on to an `http://` server).

## Testing

- **The service:** `test/emby.test.js`, against a stand-in server: the sign-in and each way it fails, the password
  in neither config.json nor the log, the row, an outage, a token turned down, signing out, the question on the
  network. The phone's page, with the real service: `test/keys-page.test.js`.
- **The launcher:** which apps are Emby's (`native/test/util_test.c`), and preview scenes of its row and its
  sign-in.
- **A real Emby server:** Emby's own Docker image, with a made-up user and a few made-up videos, thrown away
  afterwards. It's the check on what the stand-in assumes: the routes, the fields, the errors.

**What can't be checked here:** Emby's app on a TV, so its id, and that its tile gets the row. It's matched by name,
as Jellyfin's and Plex's are.

## Steps

1. `service/media-server.js` out of `service/jellyfin.js`, Jellyfin's tests passing unchanged.
2. `service/emby.js` and its tests; the phone's page; the service's routes; Settings over other apps.
3. The launcher: the source, the sheet, its tests; preview scenes.
4. The texts in the fifteen languages; README, ARCHITECTURE, CLAUDE.md, SECURITY.
5. The real server; then every test, the screens, and the pull request.
