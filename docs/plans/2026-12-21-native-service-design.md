# Home+'s service in C

Issue 119, taken up at the owner's word on 2026-12-21: the background service, until now JavaScript on the TV's own
Node (8.12 to 20.12, whichever that webOS has), becomes a program of our own, in C as the launcher is. What it does
stays as it was in 0.31.1: the launcher, the overlay's QML, the boot script, config.json and the files beside it
don't notice.

It builds on a draft of the modules written on 2026-12-20 against 0.30.0 (one C file for each of the service's, with
tests), which was read, built and run here before it was taken up. The draft had no `main`, its Home part didn't
compile, and it knew nothing of 0.31's changes.

**Not doing:**
- new features, or other answers from the API: a difference from 0.31.1 is a fault, unless it's in the list below;
- a change to the launcher or the QML;
- Node out of the repo: `tools/` and the tests in `test/` that drive a running service stay JavaScript. Nothing of
  them ships.

## Shape

One process, one thread that owns everything: `loop.c`, a `poll()` loop with timers. All modules' state is touched on
that thread only, as JavaScript's was.

| Part | Files | On the TV |
|---|---|---|
| Loop, workers | `loop.c`, `work.c`, `lookup.c` | blocking work (a request, a tree of files, a command) runs on a few worker threads, and its answer is taken up on the loop. A name is looked up on a thread of its own: `getaddrinfo()` has no limit but its own |
| Luna bus | `luna_bus.h` | `luna_ls2.c`: libluna-service2, on a thread of its own with GLib's loop. Elsewhere `luna_mock.c`: the preview harness stands in for the bus, over a socket (`HOMEPLUS_LUNA_MOCK`) |
| HTTP | `http_server.c`, `http_client.c` | the API on 127.0.0.1:47823 and the phone's page; requests out, HTTPS with OpenSSL 3 linked in (the TVs' own differ by webOS) and the certificates in `cacert.pem`. It goes by its own defaults, not the TV's `/etc/ssl/openssl.cnf`: one asking for algorithms that aren't linked in would leave no HTTPS |
| Features | a file for each of the old ones (`tmdb.c` for `tmdb.js`, ...); `service.js` itself is `apps.c`, `images.c`, `home.c`, `events.c`, `speech.c`, `stremio.c`, `shelf.c`, `open.c`, `prefs.c`, and what puts them together: `parts.c`, `api.c`, `methods.c` and `main.c` | |

`services.json` says `"engine": "native"`; Homebrew Channel's `elevate-service` makes it root as it did the Node one
(PicCap and Home Chooser are services of this kind). Default Home's recovery guard is the same program started with
`--default-home-guard`, copied beside its state so that it outlives the package.

## How the C is written

What JavaScript gave for free, each file keeps by hand:

1. **The loop's thread owns the state.** A worker gets a copy of what it needs in its job, touches nothing else, and
   its answer is read in the job's done callback.
2. **Every request calls back once, and only once**, also when it fails, is cancelled or can't be started. Some call
   back before the function returns: a caller writes nothing to its own state after the call that the callback may
   have changed or freed.
3. **After a wait, look again.** What `await` came before in JavaScript is a callback here, and the same rules hold:
   config.json is read again, then changed and written at once; a code on show, an account or a list is kept only if
   it's still the one asked about (CLAUDE.md, "An answer that comes late").
4. **Nothing from outside is cut to fit.** A fixed buffer is for what we make ourselves; what comes from the network,
   the bus or a file is measured, and refused when it's too long, never shortened without a word.
5. **Who frees what is said in the header**, beside each function that hands something over.
6. **Words** go through `tr()`, `tn()` and `problem()` as they did (`tools/locales.mjs` reads them out of the C). Log
   lines are the old ones: tests, notes and people look for them.
7. **Files and commands**: `O_CLOEXEC` everywhere, no shell where none was needed, `/tmp` only through `util.c`'s
   `tmp_*`.

## How it's checked

- `make -C service test` and `make -C service sanitize`: a test program for each module, the second under ASan and UBSan.
- The tests in `test/` that start the service and talk to it over HTTP run on the C program unchanged: they are the
  old service's own tests. Those that loaded a JavaScript module are in `service/test/` now: each old one was looked
  for there, and what a C test didn't check yet was added, before the JavaScript went.
- The old service (from git) and the new one side by side on the same stand-in webOS, asked the same things, their
  answers compared.
- The texts `tools/locales.mjs` collects from the C are the ones it collected from the JavaScript.
- The package: 32-bit ARM, only libraries the TV has, `webosbrew-ipk-verify` over every firmware from webOS 5.
- `tools/test.sh bus`: the program for the TV, from the package, on webOS's own `ls-hubd` (the toolchain has it, and
  `luna-send`) in a container, both emulated: the hub starts it when it's asked for, it answers whom it should and refuses the others,
  follows a subscription, comes back after a crash, and is started again after it was stopped. That's how a buffer
  too small for `realpath()` was found, which only the TV's build checked, and stopped at. CI runs it on the package it
  has built.

What only the TV can say is at the end of this file.

## Differences meant

- `--default-home-guard` runs our own program, not a copied script on the TV's Node.
- The service's package has no `package.json`: the version is compiled in, from `native/appinfo.json`.
- A crash starts the service again, with its last words in the log before (`crash.c`). Three in a row, and it's left
  to webOS, which starts it when something asks for it.
- The API closes a connection after each answer. Its paths are taken as they're written (`/api/./apps` is a 404), and
  a number in a request where a text belongs counts as none.
- webos-service's own two methods, `quit` and `info`, are gone: nothing asked for them.
- One HTTP client for everything, so every request has the same `User-Agent` and `Accept`, and none is sent twice:
  Node's client asked again when a connection it had kept open turned out to be closed; ours keeps none open. Why a
  connection failed is said in the system's words (`Connection refused: 192.168.1.9:8096`), not Node's (`connect
  ECONNREFUSED 192.168.1.9:8096`).
- An address is refused, where Node made something of it, when its host has letters outside ASCII (Node wrote those
  in punycode) or `%` codes, when its port is 0, or when it's longer than 8 KB.
- A request body of `null` counts as an empty one (`POST /api/close` answered it with a 500).
- A `\u0000` in a text ends it there, and half of a surrogate pair is read as U+FFFD.
- A small message goes out at once on every connection. Node's could wait 40 ms behind the one before it.
- Looking up a name counts within a request's limits, and requests for one host share it: it's asked for again once the
  last question is two seconds old, and the first answer is everyone's. A server that goes on sending JSON slowly is
  given up after four times the limit for one that says nothing.
- A config.json that can't be written is always said, in the same words (Node's were the system's, and some changes said
  nothing), and what couldn't be kept isn't done: no account is asked for a sign-in's code, nor Trakt for new tokens in
  place of old ones, which it gives once (those for a code wait in memory until they can be saved); Jellyfin and Emby
  hear of a sign-out once it's kept here. One that's there but can't be read, or is over 4 MB, is never written over: Node
  took it for an empty one. A wallpaper that can't be deleted is said too.
- Trakt's list is asked for once at a time, and whoever asks meanwhile gets the same answer: two at once each renewed
  the sign-in, and Trakt refused the second.
- The keys page says why Trakt's keys weren't saved, a sound output that can't be remembered doesn't keep the Control
  Center from opening, and a pairing with Stremio Origin that can't be saved answers with an `error`, not a 500.
- Limits: 32 servers from a search of the network, 255 bytes of a server's or a person's name, 4 KB for a media server's
  token, 16 MB for an app's icon, and a WebSocket's pings are answered only while less than 64 KB of answers wait.
- Only plain files are read whole: a pipe in the place of an app's icon is no icon.
- The recovery guard's copy is replaced after an update, and the launcher's token and language are written only when
  they aren't right already.
- The inputs' row (#125) came to main in JavaScript, after 0.31.1, and is `inputs.c` and a part of `apps.c` here. When
  the inputs change while eim is still answering, whoever waits gets an answer from after the change (it was the one from
  before). eim is asked once webOS has listed its apps, not beside it, and only for the launcher's list and Recents:
  Settings over other apps looks for media apps in the list, and needs no inputs for that.
- LG Input Hook is started when a bind of Home+'s is there and it isn't running, and its keys aren't said to be Home+'s
  while it doesn't start: Node's service took its folder for the hook, and never looked. A key can be given back to LG
  without the hook, which Node's refused.
- That Homebrew Channel skipped the boot script (its failsafe mode) is told by a mark the script leaves in /tmp. Node's
  went by the kernel's boot id, which is the same at every start of a TV that starts from a saved image, as the C3 does:
  there it took an earlier start-up's line for this one's, and never said so.

## For the TV

To be tried by the owner before this is released, as nothing here can stand in for it:

- an update over 0.31.1: the launcher elevates the new service by itself, and settings and sign-ins are still there;
- the Home button (No Flash and Watch), Settings and Input keys, over Home+, an app and an HDMI input;
- LG Input Hook not running (its `init.d/inputhook` moved away, and the TV restarted): about a minute in, the Settings
  and Input keys open Home+'s again, and `homeplus-boots.log` says what its `start` answered;
- an app that quits, standby and back, a restart of the TV (the boot script and Default Home's guard);
- the Control Center over a playing video, with its blur, and Settings and Recents over it;
- each sign-in in use, and OK on a Continue Watching card;
- Settings → Remove Home+.
