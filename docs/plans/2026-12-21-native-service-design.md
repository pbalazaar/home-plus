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
| Loop, workers | `loop.c`, `work.c` | blocking work (a request, DNS, a tree of files, a command) runs on a few worker threads, and its answer is taken up on the loop |
| Luna bus | `luna_bus.h` | `luna_ls2.c`: libluna-service2, on a thread of its own with GLib's loop. Elsewhere `luna_mock.c`: the preview harness stands in for the bus, over a socket (`HOMEPLUS_LUNA_MOCK`) |
| HTTP | `http_server.c`, `http_client.c` | the API on 127.0.0.1:47823 and the phone's page; requests out, HTTPS with OpenSSL 3 linked in (the TVs' own differ by webOS) and the certificates in `cacert.pem` |
| Features | a file for each of the old ones (`tmdb.c` for `tmdb.js`, ...); `service.js` itself is `apps.c`, `images.c`, `home.c`, `events.c`, `speech.c`, `stremio.c`, `api.c` and `main.c` | |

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
  old service's own tests. Those that loaded a JavaScript module have a C test each, checked one by one before the
  JavaScript goes.
- The old service (from git) and the new one side by side on the same stand-in webOS, asked the same things, their
  answers compared.
- The texts `tools/locales.mjs` collects from the C are the ones it collected from the JavaScript.
- The package: 32-bit ARM, only libraries the TV has, `webosbrew-ipk-verify` over every firmware from webOS 5.

No test here reaches the TV's real bus. What only the TV can say is at the end of this file.

## Differences meant

- `--default-home-guard` runs our own program, not a copied script on the TV's Node.
- The service's package has no `package.json`: the version is compiled in, from `native/appinfo.json`.

## For the TV

To be tried by the owner before this is released, as nothing here can stand in for it:

- an update over 0.31.1: the launcher elevates the new service by itself, and settings and sign-ins are still there;
- the Home button (No Flash and Watch), Settings and Input keys, over Home+, an app and an HDMI input;
- an app that quits, standby and back, a restart of the TV (the boot script and Default Home's guard);
- the Control Center over a playing video, with its blur, and Settings and Recents over it;
- each sign-in in use, and OK on a Continue Watching card;
- Settings → Remove Home+.
